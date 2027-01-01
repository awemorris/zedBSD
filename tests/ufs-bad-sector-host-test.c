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
 * 63 MiB.  Most scenarios leave it unmounted and write its blocks through
 * the cache themselves, each with the owner a file system would name (0 for
 * metadata); the last ones mount it and write files and directories, whose
 * blocks UFS names.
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
 *   flush-failed      the flusher goes past a line that failed, and tries it again
 *                     when its turn comes round
 *   flush-many        fifty bad lines ahead of a good one
 *   flush-slow        slow bad lines end a pass after the time for failures
 *   flush-younger     of two lines that failed, the younger heals and is written
 *   flush-skip-disk   a failure that says nothing of the bytes skips the disk
 *   flush-other-disk  a disk past the time for failures does not hold another
 *   flush-other-failed  another disk's failed line keeps its place then
 *   flush-hold        a pass holds the dirty list's lock for a bounded run of lines
 *   flush-hold-gone   lines that go between two such runs leave the walk sound
 *   spacing           a failure counts five seconds after the last counted one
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
 *   claim-gone        what a claim's owner wrote outlives a line that kept failing
 *   claim-gone-vector the same on a disk that takes page lists
 *   claim-gone-error  the same after an error that ended the line's write
 *   claim-going       a claim that goes while the line is being written
 *   claim-lose        the rest of a line stays usable after a loss by a claim
 *   claim-lose-unread a claimed block that cannot be read is not answered stale
 *   claim-rewritten   a block written again after its claim is the line's own
 *   claim-cluster     a line that left a block out joins no run of lines
 *   claim-pinned      a claim that passes while a journal holds the line
 *   claim-run         only the claimed block of a run is left out
 *   claim-commit      a commit writes its zeroes on a volume with a claimed file
 *   claim-truncate    a truncation into a block does the same
 *   claim-cache       the page cache's writes reach such a volume, and the
 *                     commit keeps their bytes
 *   claim-cache-vector the same on a disk that takes page lists
 *   lose-room         no block is given up without being told
 *   one-sync          the three steps of one sync count a failure once
 *   line-through      a write through answers for its own blocks
 *   timeout-after     a sector that times out does not starve the lines past it
 *   timeout-suspect   a pass ended by the line tried first goes on where it was
 *   part-start        a partition that begins in a line judges only its blocks
 *   part-end          the same for one that ends in a line
 *   cluster-after-bad one bad line leaves the others written together
 *   suspect-pinned    the last failed line is remembered while a journal holds it
 *   null-cut          a plain sync cut short says so
 *   keep-content      content is kept when nobody can tell its file
 *   whole-lost        a line given up whole is read from the disk again
 *   third-owner       a third file in a line is told as nobody in particular
 *   error-counts      which failures are counted, and a flush that restarts
 *   line-runs         whole lines written together keep their file's number
 *   meanwhile         other operations on a line while it is written apart
 *   count-apart       two partitions' failures in one line are counted apart
 *   count-journaled   content and journaled metadata of one line are counted apart
 *   count-reset       metadata written again starts its count over
 *   tail-bad          a bad sector under a small file's bytes is that file's loss
 *   through-bad       the same on a volume that writes through, without a journal
 *   through-free-bad  a new block there whose zeroes cannot be written is passed over
 *   through-free-bad-all  when none of the next ones takes them, the change fails alone
 *   journal-header-bad  a journal whose header the disk refuses is not made, and nothing of it is left to write
 *   journal-record-bad  the same when the disk refuses a commit record
 *   journal-indirect-bad  the same when the disk refuses an indirect block of the journal's file
 *   journal-payload-bad  a commit the disk refuses in a slot stops the volume once; the next mounts make the
 *                     journal again, check it and write through, until the sector is good
 *   journal-record-late-bad  the same when the disk refuses a commit record after the journal was made
 *   journal-make-plain  a new volume's journal is made without writing every block of it
 *   through-slow      a barrier cut short by slow bad content fails its change
 *   edge-home         bad content beside directories on a volume off its lines
 *   edge-home-aligned the same on a volume that starts on a line
 *   lost-other        a loss is not told to a later file given the same number,
 *                     and content of a file that cannot be told names none
 *   every-write       a new and an overwritten block each name their file
 *   tail-clear        a block a truncation writes through the cache names its file
 *   tail-log          a bad record of the tail journal is no file's loss
 *   snapshot-record   a bad record of a snapshot is no file's loss
 *   fsync-other       another file's fsync succeeds beside bad content
 *   stop-metadata     metadata that fails three syncs apart stops the volume
 *   stop-flush        a flush that fails three syncs apart stops the volume
 *   stop-barrier      a barrier's failures count as a sync's do
 *   stop-transient    errnos that pass by themselves stop nothing
 *   stop-recovered    a success between the failures starts the count over
 *   stop-call         the file system's stop refuses the later writes
 *   stop-nomem        a commit short of memory leaves the rest written and counted
 *   stop-refused      a disk that refuses the flush beside such a commit stops the volume
 *   stop-slow         tries of a slow disk are spaced from the end of the last one
 *   line-shutdown-limit  a shutdown gives up a volume whose flush times out for ever
 *   line-shutdown-bio  a shutdown is charged the time of failures, not of successes beside them,
 *                      and says only the bytes it wrote
 *   lines-once         a shutdown writes every line of lines that each fail once
 *   lines-once-many    the same with three times as many
 *   lines-dead         lines that time out for ever are given up: 6 s a failure
 *   lines-dead-30      the same, 30 s a failure
 *   lines-dead-90      the same, 90 s a failure
 *   lines-dead-content  the same for lines of files that fail with EIO
 *   line-rest-written  one line of five fails 6 times: the last tries write it, and nothing is said
 *   line-rest-lost     one fails 9 times: it is lost, and the log counts it
 *   line-rest-flush-dead  every flush fails: the log gives the error and no count
 *   line-rest-flush-last  only the flush after the last tries fails: the same
 *   lines-of-the-range  the count of a disk's dirty lines leaves a neighbour's out
 *   close-discards-ranges  a journal that goes without a commit writes nothing of its changes
 *   left-slow  slow bad lines ahead of a good one
 *   left-timeout  lines that time out stop nothing behind them
 *   left-nomem  a line short of memory is tried again
 *   left-pages  a run that failed whole is written line by line
 *   left-limit  the failing writes end at their limit
 *   left-one-command  one long failed command ends the writes
 *   left-one-command-timeout  the same for one that times out
 *   left-two-commands  a shorter failed command leaves room for one more
 *   left-refused  a disk that refuses writes gets one request
 *   left-gone-during  the medium goes during the writes
 *   left-dead-eio  a disk that fails everything at once is given up
 *   left-fast-bad  one block that fails at once is not the disk
 *   left-fast-bad-run  a long run of them is read once
 *   left-leap  the jumps over bad lines reach the good one behind
 *   left-busy-failing  another holder's failed write counts
 *   left-pinned  a journal's pinned blocks are not written
 *   left-flush-fails  a failed flush is told
 *   line-discard  what is given up is counted and read again
 *   line-discard-pinned  pinned blocks are given up too
 *   line-discard-edge-start  a neighbour keeps its blocks of a shared line
 *   line-discard-edge-end  the same for a partition that ends in it
 *   line-discard-edge-pinned  the neighbour's pin stays
 *   line-discard-edge-stale-pin  a pin of the given-up blocks goes
 *   line-discard-edge-gone  a disk that failed is not read
 *   line-discard-edge-bad-read  a failed read ends the reading
 *   line-discard-busy  a held line is waited for last
 *   line-discard-counts  the disk's counts are forgotten
 *   left-revoked  a medium already gone takes no write and is given up
 *   left-revoked-during  the same for one that goes during the writes
 *   left-revoked-backing  the same for a medium lost behind the disk
 *   lost-lines-discard  lines a removed medium never took are counted in one log line
 *   lost-lines-partition  the lines written through a partition are said of the disk
 *   lost-lines-none    a removed medium with nothing left to write says nothing
 *   lost-lines-discarded  nor does it count lines discarded while it was there
 *   lost-lines-held    a line held while the cache is emptied: one line, with all of them
 *   lost-lines-shutdown  a shutdown says what a removed disk still in use had not taken
 *   lost-lines-shutdown-none  and says nothing where there was nothing
 *   lost-lines-stopped-gone  a shutdown after a stopped discard says what that one gave up
 *   lost-lines-stopped-left  the same with what is still in the cache added
 *   lost-lines-said-once  a discard that ends after the shutdown said it says nothing
 *   lost-lines-during  a shutdown while the cache is being emptied says every line once
 *   lost-lines-taken-once  the number of a disk is given out once, whoever asks again
 *   lost-lines-mid-write  a medium that goes during the shutdown's writes takes every line
 *   left-not-live  the same for a partition that is no longer live
 *   left-edge  a shared line's writes take the partition's own blocks
 *   left-again  later writes try a line that failed again
 *   left-busy-many  refusals for memory or as busy do not ask the disk
 *   left-probe-once  the disk is asked once, and not after a write worked
 *   line-discard-edge-both  one failed read ends the reading of both ends
 *   line-discard-keep-count  a neighbour's counted failures stay
 *   line-discard-neighbours  the lines of the others stay and are written
 *   range-discard-edge   a range keeps its neighbours' blocks of shared lines
 *   range-discard-lines  its dirty, pinned and clean lines leave the cache
 *   range-discard-inside  a range inside one line keeps the line's other blocks
 *   range-discard-busy   a held line is left, and the rest of the range goes on
 *   range-discard-bad-read  a failed read ends the reading for the later calls
 *   range-discard-gone   a disk whose medium is gone keeps everything
 *   range-discard-journal  a journal discarded at unmount keeps a neighbour's block
 *   range-discard-journal-read  and reads a disk that stopped answering once
 *   range-discard-stale-pin  a commit that shares a line with a discarded one is replayed onto the disk
 *   range-discard-reread  blocks given up unread are read from the disk by the next reader
 *   drop-range           invalidations of ranges, against a model of the lines
 *   drop-range-wide      the same with ranges wider than the hash table
 *   drop-range-many      many one-block ranges of a large cache, and its time
 *   told-mapping  the page cache is told of content given up, as a barrier then answers 0
 *   told-evicted  a file with a loss nobody was told of leaves the memory last
 *   told-absent   a file out of memory when it lost content is told when it is back
 *   told-full     a file with a loss leaves the memory when no other can
 *   reclaim-short  an unlinked file that could not be freed is freed by the next mount
 *   reclaim-short-through  the same on a volume that writes through
 *
 * The volume stops only for metadata and the flush: the scenarios with bad
 * content above check that no line says that it stopped.
 *
 * Build and run it with tests/ufs-bad-sector-host-test.sh.  The last line of
 * a scenario that passes is "NAME: PASS".
 */

#include <uapi/snapshot.h>
#include <uapi/statvfs.h>
#include "kern/vm/object-internal.h"
#include "volume-host-harness.inc"
#include "volume-host-vm-resize.inc"

/* The first block of the lines most scenarios write. */
#define TEST_LINE	800U

/* The blocks of a line of a 512-byte disk. */
#define TEST_LINE_BLOCKS	8U

/* More files than the inode cache holds. */
#define TEST_INODES	16385U

/* Where the superblock says that the volume was unmounted whole, in bytes. */
#define TEST_CLEAN_MARK	(65536U + 209U)

/* The volume as it was after its last commit, for the journal scenarios. */
static uint8_t range_before[64U * 1024U * 1024U];

/* The lines of the invalidation model, from a block of the disk, and its operations. */
#define DROP_LINES	48U
#define DROP_BASE	800U
#define DROP_BLOCKS	(DROP_LINES * TEST_LINE_BLOCKS)
#define DROP_STEPS	4000U

/* The wide disk has more lines than the cache's hash table has buckets. */
#define WIDE_BLOCKS	(1U << 20)
#define WIDE_STORED	(DROP_BASE + DROP_BLOCKS)

/* The lines a scenario reads of a disk, as many as the volume has. */
#define MANY_LINES	16128U
#define MANY_RANGES	2048U

/* What the model knows of one line. */
struct drop_line {
	int cached;
	int dirty;
	int pinned;
	uint8_t cache_value;
	uint8_t disk_value;
	struct buf *held;
};

/* The model of the lines of one disk, whose blocks from block 0 are in stored. */
struct drop_model {
	struct disk *disk;
	uint8_t *stored;
	struct drop_line lines[DROP_LINES];
	uint64_t other_buffers;
	uint64_t other_dirty;
	uint32_t random;
	int wide;
	uint8_t value;
	unsigned busy_answers;
	unsigned clean_answers;
};

/* The stored blocks of the wide disk; the rest of it reads as zero. */
static uint8_t wide_stored[WIDE_STORED * TEST_SECTOR];

/* The file the page cache was told of last that it lost content, and why. */
static struct inode *mapping_lost;
static int mapping_error;

/* The processor time used, in microseconds on the host. */
long clock(void);

static void scenario_line_mixed(void);
static void scenario_line_skip(void);
static void scenario_line_skip_vector(void);
static void scenario_flush_failed(void);
static void scenario_flush_many(void);
static void scenario_flush_slow(void);
static void scenario_flush_younger(void);
static void scenario_flush_skip_disk(void);
static void scenario_flush_other_disk(void);
static void scenario_flush_other_failed(void);
static void scenario_flush_hold(void);
static void drop_walked_lines(void);
static void scenario_flush_hold_gone(void);
static void scenario_spacing(void);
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
static void scenario_claim_gone(void);
static void scenario_claim_gone_vector(void);
static void scenario_claim_gone_error(void);
static void scenario_claim_going(void);
static void claim_gone(void);
static void owner_writes(uint64_t block);
static void scenario_lose_room(void);
static void scenario_one_sync(void);
static void scenario_line_through(void);
static void scenario_timeout_after(void);
static void scenario_timeout_suspect(void);
static void scenario_part_start(void);
static void scenario_part_end(void);
static void scenario_cluster_after_bad(void);
static void scenario_suspect_pinned(void);
static void scenario_null_cut(void);
static void scenario_keep_content(void);
static void scenario_whole_lost(void);
static void scenario_third_owner(void);
static void scenario_error_counts(void);
static void scenario_line_runs(void);
static void scenario_meanwhile(void);
static void scenario_count_apart(void);
static void scenario_count_journaled(void);
static void scenario_count_reset(void);
static void scenario_tail_bad(void);
static void scenario_through_bad(void);
static void scenario_through_free_bad(void);
static void scenario_through_free_bad_all(void);
static void journal_refused(uint64_t offset);
static void scenario_journal_header_bad(void);
static void scenario_journal_record_bad(void);
static void scenario_journal_indirect_bad(void);
static void journal_commit_refused(const uint64_t *offsets, unsigned count);
static void scenario_journal_payload_bad(void);
static void scenario_journal_record_late_bad(void);
static void count_written(const struct bio *bio, int error);
static void scenario_journal_make_plain(void);
static void scenario_through_slow(void);
static void scenario_edge_home(void);
static void scenario_edge_home_aligned(void);
static void scenario_lost_other(void);
static void scenario_every_write(void);
static void scenario_tail_clear(void);
static void scenario_tail_log(void);
static void scenario_snapshot_record(void);
static void scenario_fsync_other(void);
static void scenario_stop_metadata(void);
static void scenario_stop_flush(void);
static void scenario_stop_barrier(void);
static void scenario_stop_transient(void);
static void scenario_stop_recovered(void);
static void scenario_stop_call(void);
static void scenario_stop_nomem(void);
static void scenario_stop_refused(void);
static void scenario_stop_slow(void);
static void scenario_line_shutdown_limit(void);
static void scenario_line_shutdown_bio(void);
static int plain_request(enum bio_op op);
static void scenario_lines_once(void);
static void scenario_lines_once_many(void);
static void scenario_lines_dead(void);
static void scenario_lines_dead_30(void);
static void scenario_lines_dead_90(void);
static void scenario_lines_dead_content(void);
static void scenario_line_rest_written(void);
static void scenario_line_rest_lost(void);
static void scenario_line_rest_flush_dead(void);
static void scenario_line_rest_flush_last(void);
static void one_bad_line(int fails);
static void scenario_lines_of_the_range(void);
static uint64_t spread_line(unsigned n);
static void leave_bad_lines(unsigned count, uint64_t owner, int times);
static unsigned shutdown_until_done(void);
static void lines_pass_once(unsigned count, unsigned tries_expected);
static void lines_given_up(uint64_t owner, unsigned cost_ms, unsigned tries_expected, unsigned seconds);
static void scenario_close_discards_ranges(void);
static void scenario_left_slow(void);
static void scenario_left_timeout(void);
static void scenario_left_nomem(void);
static void scenario_left_pages(void);
static void scenario_left_limit(void);
static void scenario_left_one_command(void);
static void scenario_left_one_command_timeout(void);
static void scenario_left_two_commands(void);
static void scenario_left_refused(void);
static void scenario_left_gone_during(void);
static void scenario_left_dead_eio(void);
static void scenario_left_fast_bad(void);
static void scenario_left_fast_bad_run(void);
static void scenario_left_leap(void);
static void scenario_left_busy_failing(void);
static void scenario_left_pinned(void);
static void scenario_left_flush_fails(void);
static void scenario_line_discard(void);
static void scenario_line_discard_pinned(void);
static void scenario_line_discard_edge_start(void);
static void scenario_line_discard_edge_end(void);
static void scenario_line_discard_edge_pinned(void);
static void scenario_line_discard_edge_stale_pin(void);
static void scenario_line_discard_edge_gone(void);
static void scenario_line_discard_edge_bad_read(void);
static void scenario_line_discard_busy(void);
static void scenario_line_discard_counts(void);
static void scenario_left_revoked(void);
static void scenario_left_revoked_during(void);
static void scenario_left_revoked_backing(void);
static void scenario_number_again(void);
static void scenario_rename_shorter(void);
static void scenario_sync_flushes_rest(void);
void vm_object_content_lost(struct inode *inode, int error);
static void put_out(ino_t number);
static int in_memory(ino_t number);
static struct inode *find_file(const char *name);
static int fsync_opened(const char *name);
static void scenario_told_mapping(void);
static void scenario_told_evicted(void);
static void scenario_told_absent(void);
static void scenario_told_full(void);
static void scenario_lost_lines_discard(void);
static void scenario_lost_lines_partition(void);
static void scenario_lost_lines_none(void);
static void scenario_lost_lines_discarded(void);
static void scenario_lost_lines_held(void);
static void scenario_lost_lines_shutdown(void);
static void scenario_lost_lines_shutdown_none(void);
static void scenario_lost_lines_stopped_gone(void);
static void scenario_lost_lines_stopped_left(void);
static void scenario_lost_lines_said_once(void);
static void scenario_lost_lines_during(void);
static void scenario_lost_lines_taken_once(void);
static void scenario_lost_lines_mid_write(void);
static void scenario_left_not_live(void);
static void scenario_left_edge(void);
static void scenario_left_again(void);
static void scenario_left_busy_many(void);
static void scenario_left_probe_once(void);
static void scenario_line_discard_edge_both(void);
static void scenario_line_discard_keep_count(void);
static void scenario_line_discard_neighbours(void);
static void scenario_range_discard_edge(void);
static void scenario_range_discard_lines(void);
static void scenario_range_discard_inside(void);
static void scenario_range_discard_busy(void);
static void scenario_range_discard_bad_read(void);
static void scenario_range_discard_gone(void);
static void scenario_range_discard_journal(void);
static void scenario_range_discard_journal_read(void);
static void scenario_range_discard_stale_pin(void);
static void scenario_range_discard_reread(void);
static void journal_lines(uint64_t *blocks);
static void scenario_drop_range(void);
static void scenario_drop_range_wide(void);
static void scenario_drop_range_many(void);
static int wide_submit(struct disk *disk, struct bio *bio);
static void wide_move(enum bio_op op, size_t offset, uint8_t *memory, size_t bytes);
static struct disk *wide_disk(void);
static unsigned drop_random(struct drop_model *model, unsigned limit);
static void drop_run(struct drop_model *model);
static void drop_start(struct drop_model *model);
static void drop_step(struct drop_model *model);
static void drop_read(struct drop_model *model, unsigned line);
static void drop_write(struct drop_model *model, unsigned line, int pinned);
static void drop_unpin(struct drop_model *model, unsigned line);
static void drop_hold(struct drop_model *model, unsigned line);
static void drop_invalidate(struct drop_model *model);
static void drop_check(struct drop_model *model);
static void drop_end(struct drop_model *model);
static void range_disks(struct disk **own, struct disk **before, struct disk **after);
static void line_image(struct disk *disk, uint64_t block, uint8_t *data);
static void given_up_lost(struct disk *disk, struct buf_left *left, uint64_t dirty);
static void nothing_later(void);
static void lose_medium_now(void);
static void short_of_memory(uint64_t journal);
static void failing_syncs(void);
static void stopped_ends(void);
static int refused_directory(const char *name);
static uint64_t find_magic(const char *magic);
static uint64_t block_sector(struct inode *inode, unsigned bytes);
static void lose_content(void);
static void edge_home(void);
static void volume_mount(int flags);
static void make_directory(struct inode *parent, const char *name, struct inode **made);
static int have_directory(const char *name);
static void remount_volume(void);
static uint64_t dirty_bytes(void);
static uint64_t left_line(unsigned n);
static void dirty_lines(uint64_t block, unsigned count);
static void dirty_whole(uint64_t block, uint64_t owner, uint8_t value);
static void bad_line(uint64_t block, int is);
static void given_up(struct disk *disk, struct buf_left *left, uint64_t clean);
static void left_one_command(int errno_of_it, uint64_t cost, unsigned requests);
static void lose_medium_third(void);
static void fail_held_line(void);
static void edge_disks(int start, struct disk **own, struct disk **other);
static uint8_t disk_byte(struct disk *disk, uint64_t block);
static void release_held_line(void);
static struct inode *small_file(const char *name, unsigned bytes, uint8_t value);
static void reclaim_short(int flags);
static void volume_room(uint64_t *blocks, uint64_t *files);
static void scenario_reclaim_short(void);
static void scenario_reclaim_short_through(void);
static uint64_t volume_free_blocks(void);
static uint64_t volume_block_sectors(void);
static int small_write(struct inode *inode, unsigned bytes, uint8_t value);
static uint64_t small_sector(struct inode *inode, unsigned bytes);
static uint64_t find_value(uint8_t value);
static int fsync_inode(struct inode *inode);
static struct disk *partition(const char *name, uint64_t offset, uint64_t count);
static int sync_of(struct disk *disk);
static void put_on(struct disk *disk, uint64_t block, uint64_t owner, uint8_t value);
static void shared_line(uint64_t own_offset, uint64_t own_count, uint64_t other_offset, uint64_t other_count, uint64_t own_block);
static void meanwhile(void);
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

/* The bytes of the writes count_written() has seen since it was last zeroed. */
static uint64_t written_bytes;

/* The scenarios by name. */
static void scenario_claim_lose(void);
static void scenario_claim_lose_unread(void);
static void scenario_claim_rewritten(void);
static void scenario_claim_cluster(void);
static void scenario_claim_pinned(void);
static void scenario_claim_run(void);
static void scenario_claim_commit(void);
static void scenario_claim_truncate(void);
static void claim_cache(int vector);
static ssize_t no_fallback(void *argument, off_t offset, const void *data, size_t length);
static void scenario_claim_cache(void);
static void scenario_claim_cache_vector(void);
static const struct scenario scenarios[] = {
	{ "claim-lose", scenario_claim_lose },
	{ "claim-lose-unread", scenario_claim_lose_unread },
	{ "claim-rewritten", scenario_claim_rewritten },
	{ "claim-cluster", scenario_claim_cluster },
	{ "claim-pinned", scenario_claim_pinned },
	{ "claim-run", scenario_claim_run },
	{ "claim-commit", scenario_claim_commit },
	{ "claim-truncate", scenario_claim_truncate },
	{ "claim-cache", scenario_claim_cache },
	{ "claim-cache-vector", scenario_claim_cache_vector },
	{ "line-mixed", scenario_line_mixed },
	{ "line-skip", scenario_line_skip },
	{ "line-skip-vector", scenario_line_skip_vector },
	{ "flush-failed", scenario_flush_failed },
	{ "flush-many", scenario_flush_many },
	{ "flush-slow", scenario_flush_slow },
	{ "flush-younger", scenario_flush_younger },
	{ "flush-skip-disk", scenario_flush_skip_disk },
	{ "flush-other-disk", scenario_flush_other_disk },
	{ "flush-other-failed", scenario_flush_other_failed },
	{ "flush-hold", scenario_flush_hold },
	{ "flush-hold-gone", scenario_flush_hold_gone },
	{ "spacing", scenario_spacing },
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
	{ "claim-gone", scenario_claim_gone },
	{ "claim-gone-vector", scenario_claim_gone_vector },
	{ "claim-gone-error", scenario_claim_gone_error },
	{ "claim-going", scenario_claim_going },
	{ "lose-room", scenario_lose_room },
	{ "one-sync", scenario_one_sync },
	{ "line-through", scenario_line_through },
	{ "timeout-after", scenario_timeout_after },
	{ "timeout-suspect", scenario_timeout_suspect },
	{ "part-start", scenario_part_start },
	{ "part-end", scenario_part_end },
	{ "cluster-after-bad", scenario_cluster_after_bad },
	{ "suspect-pinned", scenario_suspect_pinned },
	{ "null-cut", scenario_null_cut },
	{ "keep-content", scenario_keep_content },
	{ "whole-lost", scenario_whole_lost },
	{ "third-owner", scenario_third_owner },
	{ "error-counts", scenario_error_counts },
	{ "line-runs", scenario_line_runs },
	{ "meanwhile", scenario_meanwhile },
	{ "count-apart", scenario_count_apart },
	{ "count-journaled", scenario_count_journaled },
	{ "count-reset", scenario_count_reset },
	{ "tail-bad", scenario_tail_bad },
	{ "through-bad", scenario_through_bad },
	{ "through-free-bad", scenario_through_free_bad },
	{ "through-free-bad-all", scenario_through_free_bad_all },
	{ "journal-header-bad", scenario_journal_header_bad },
	{ "journal-record-bad", scenario_journal_record_bad },
	{ "journal-indirect-bad", scenario_journal_indirect_bad },
	{ "journal-payload-bad", scenario_journal_payload_bad },
	{ "journal-record-late-bad", scenario_journal_record_late_bad },
	{ "journal-make-plain", scenario_journal_make_plain },
	{ "through-slow", scenario_through_slow },
	{ "edge-home", scenario_edge_home },
	{ "edge-home-aligned", scenario_edge_home_aligned },
	{ "lost-other", scenario_lost_other },
	{ "every-write", scenario_every_write },
	{ "tail-clear", scenario_tail_clear },
	{ "tail-log", scenario_tail_log },
	{ "snapshot-record", scenario_snapshot_record },
	{ "fsync-other", scenario_fsync_other },
	{ "stop-metadata", scenario_stop_metadata },
	{ "stop-flush", scenario_stop_flush },
	{ "stop-barrier", scenario_stop_barrier },
	{ "stop-transient", scenario_stop_transient },
	{ "stop-recovered", scenario_stop_recovered },
	{ "stop-call", scenario_stop_call },
	{ "stop-nomem", scenario_stop_nomem },
	{ "stop-refused", scenario_stop_refused },
	{ "stop-slow", scenario_stop_slow },
	{ "line-shutdown-limit", scenario_line_shutdown_limit },
	{ "line-shutdown-bio", scenario_line_shutdown_bio },
	{ "lines-once", scenario_lines_once },
	{ "lines-once-many", scenario_lines_once_many },
	{ "lines-dead", scenario_lines_dead },
	{ "lines-dead-30", scenario_lines_dead_30 },
	{ "lines-dead-90", scenario_lines_dead_90 },
	{ "lines-dead-content", scenario_lines_dead_content },
	{ "line-rest-written", scenario_line_rest_written },
	{ "line-rest-lost", scenario_line_rest_lost },
	{ "line-rest-flush-dead", scenario_line_rest_flush_dead },
	{ "line-rest-flush-last", scenario_line_rest_flush_last },
	{ "lines-of-the-range", scenario_lines_of_the_range },
	{ "close-discards-ranges", scenario_close_discards_ranges },
	{ "left-slow", scenario_left_slow },
	{ "left-timeout", scenario_left_timeout },
	{ "left-nomem", scenario_left_nomem },
	{ "left-pages", scenario_left_pages },
	{ "left-limit", scenario_left_limit },
	{ "left-one-command", scenario_left_one_command },
	{ "left-one-command-timeout", scenario_left_one_command_timeout },
	{ "left-two-commands", scenario_left_two_commands },
	{ "left-refused", scenario_left_refused },
	{ "left-gone-during", scenario_left_gone_during },
	{ "left-dead-eio", scenario_left_dead_eio },
	{ "left-fast-bad", scenario_left_fast_bad },
	{ "left-fast-bad-run", scenario_left_fast_bad_run },
	{ "left-leap", scenario_left_leap },
	{ "left-busy-failing", scenario_left_busy_failing },
	{ "left-pinned", scenario_left_pinned },
	{ "left-flush-fails", scenario_left_flush_fails },
	{ "line-discard", scenario_line_discard },
	{ "line-discard-pinned", scenario_line_discard_pinned },
	{ "line-discard-edge-start", scenario_line_discard_edge_start },
	{ "line-discard-edge-end", scenario_line_discard_edge_end },
	{ "line-discard-edge-pinned", scenario_line_discard_edge_pinned },
	{ "line-discard-edge-stale-pin", scenario_line_discard_edge_stale_pin },
	{ "line-discard-edge-gone", scenario_line_discard_edge_gone },
	{ "line-discard-edge-bad-read", scenario_line_discard_edge_bad_read },
	{ "line-discard-busy", scenario_line_discard_busy },
	{ "line-discard-counts", scenario_line_discard_counts },
	{ "left-revoked", scenario_left_revoked },
	{ "left-revoked-during", scenario_left_revoked_during },
	{ "left-revoked-backing", scenario_left_revoked_backing },
	{ "lost-lines-discard", scenario_lost_lines_discard },
	{ "lost-lines-partition", scenario_lost_lines_partition },
	{ "lost-lines-none", scenario_lost_lines_none },
	{ "lost-lines-discarded", scenario_lost_lines_discarded },
	{ "lost-lines-held", scenario_lost_lines_held },
	{ "lost-lines-shutdown", scenario_lost_lines_shutdown },
	{ "lost-lines-shutdown-none", scenario_lost_lines_shutdown_none },
	{ "lost-lines-stopped-gone", scenario_lost_lines_stopped_gone },
	{ "lost-lines-stopped-left", scenario_lost_lines_stopped_left },
	{ "lost-lines-said-once", scenario_lost_lines_said_once },
	{ "lost-lines-during", scenario_lost_lines_during },
	{ "lost-lines-taken-once", scenario_lost_lines_taken_once },
	{ "lost-lines-mid-write", scenario_lost_lines_mid_write },
	{ "left-not-live", scenario_left_not_live },
	{ "left-edge", scenario_left_edge },
	{ "left-again", scenario_left_again },
	{ "left-busy-many", scenario_left_busy_many },
	{ "left-probe-once", scenario_left_probe_once },
	{ "line-discard-edge-both", scenario_line_discard_edge_both },
	{ "line-discard-keep-count", scenario_line_discard_keep_count },
	{ "line-discard-neighbours", scenario_line_discard_neighbours },
	{ "range-discard-edge", scenario_range_discard_edge },
	{ "range-discard-lines", scenario_range_discard_lines },
	{ "range-discard-inside", scenario_range_discard_inside },
	{ "range-discard-busy", scenario_range_discard_busy },
	{ "range-discard-bad-read", scenario_range_discard_bad_read },
	{ "range-discard-gone", scenario_range_discard_gone },
	{ "range-discard-journal", scenario_range_discard_journal },
	{ "range-discard-journal-read", scenario_range_discard_journal_read },
	{ "range-discard-stale-pin", scenario_range_discard_stale_pin },
	{ "range-discard-reread", scenario_range_discard_reread },
	{ "drop-range", scenario_drop_range },
	{ "drop-range-wide", scenario_drop_range_wide },
	{ "drop-range-many", scenario_drop_range_many },
	{ "number-again", scenario_number_again },
	{ "rename-shorter", scenario_rename_shorter },
	{ "sync-flushes-rest", scenario_sync_flushes_rest },
	{ "told-mapping", scenario_told_mapping },
	{ "told-evicted", scenario_told_evicted },
	{ "told-absent", scenario_told_absent },
	{ "told-full", scenario_told_full },
	{ "reclaim-short", scenario_reclaim_short },
	{ "reclaim-short-through", scenario_reclaim_short_through }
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

	/* Some scenarios' volumes are partitions that begin inside a line. */
	if (argc >= 2 && kern_strcmp(argv[1], "edge-start") == 0)
		partition_shift = 4;
	if (argc >= 2 && kern_strcmp(argv[1], "edge-home") == 0)
		partition_shift = 4;
	if (argc >= 2 && kern_strcmp(argv[1], "tail-clear") == 0)
		partition_shift = 4;
	if (argc >= 2 && kern_strcmp(argv[1], "range-discard-journal") == 0)
		partition_shift = 4;
	if (argc >= 2 && kern_strcmp(argv[1], "range-discard-journal-read") == 0)
		partition_shift = 4;
	if (argc >= 2 && kern_strcmp(argv[1], "range-discard-stale-pin") == 0)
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

/*
 * A line that cannot be written does not end a pass of the flusher: the lines
 * behind it are written, and it waits at the end until it is old enough again.
 */
static void
scenario_flush_failed(void)
{
	unsigned n;
	unsigned before;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (n = 0; n < 4; n++)
		put_block(TEST_LINE + n * TEST_LINE_BLOCKS, 0, (uint8_t)(n + 1));
	bad(TEST_LINE, 1);

	/* One pass meets the bad line and goes on to the three others. */
	pass_time(5000);
	before = write_requests;
	flusher_pass();
	CHECK(write_requests == before + 4);
	CHECK(write_log[before % TEST_WRITE_LOG] == TEST_LINE);
	for (n = 1; n < 4; n++)
		CHECK(image_byte(TEST_LINE + n * TEST_LINE_BLOCKS) == n + 1);

	/* Old enough again, it is tried once a pass, and before a line dirtied later. */
	put_block(TEST_LINE + 4 * TEST_LINE_BLOCKS, 0, 5);
	pass_time(5000);
	before = write_requests;
	flusher_pass();
	CHECK(write_requests == before + 2);
	CHECK(write_log[before % TEST_WRITE_LOG] == TEST_LINE);
	CHECK(image_byte(TEST_LINE + 4 * TEST_LINE_BLOCKS) == 5);

	/* Healed, it is written, and nothing is left. */
	bad(TEST_LINE, 0);
	pass_time(5000);
	flusher_pass();
	CHECK(image_byte(TEST_LINE) == 1);
	before = write_requests;
	pass_time(5000);
	flusher_pass();
	CHECK(write_requests == before);
}

/* A good line behind fifty bad ones is written by the first pass. */
static void
scenario_flush_many(void)
{
	unsigned n;
	unsigned before;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (n = 0; n <= 50; n++) {
		put_block(TEST_LINE + n * TEST_LINE_BLOCKS, 0, (uint8_t)(n + 1));
		if (n < 50)
			bad(TEST_LINE + n * TEST_LINE_BLOCKS, 1);
	}

	pass_time(5000);
	before = write_requests;
	flusher_pass();
	CHECK(write_requests == before + 51);
	CHECK(image_byte(TEST_LINE + 50 * TEST_LINE_BLOCKS) == 51);
}

/*
 * Bad lines that take a second each end a pass after ten seconds of them; the
 * line behind them is written by the third pass, not left for ever.
 */
static void
scenario_flush_slow(void)
{
	unsigned n;
	unsigned before;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (n = 0; n <= 20; n++) {
		put_block(TEST_LINE + n * TEST_LINE_BLOCKS, 0, (uint8_t)(n + 1));
		if (n < 20)
			bad(TEST_LINE + n * TEST_LINE_BLOCKS, 1);
	}
	fail_cost = 1000;

	/* The first ten, then the other ten: the good line stays ahead of the first ten. */
	pass_time(5000);
	before = write_requests;
	flusher_pass();
	CHECK(write_requests == before + 10);
	before = write_requests;
	pass_time(5000);
	flusher_pass();
	CHECK(write_requests == before + 10);
	CHECK(write_log[before % TEST_WRITE_LOG] == TEST_LINE + 10 * TEST_LINE_BLOCKS);
	CHECK(image_byte(TEST_LINE + 20 * TEST_LINE_BLOCKS) == 0);

	before = write_requests;
	pass_time(5000);
	flusher_pass();
	CHECK(write_log[before % TEST_WRITE_LOG] == TEST_LINE + 20 * TEST_LINE_BLOCKS);
	CHECK(image_byte(TEST_LINE + 20 * TEST_LINE_BLOCKS) == 21);
}

/* Two lines fail; the younger heals, and the flusher writes it. */
static void
scenario_flush_younger(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(TEST_LINE, 0, 1);
	put_block(TEST_LINE + TEST_LINE_BLOCKS, 0, 2);
	bad(TEST_LINE, 1);
	bad(TEST_LINE + TEST_LINE_BLOCKS, 1);

	pass_time(5000);
	flusher_pass();
	bad(TEST_LINE + TEST_LINE_BLOCKS, 0);
	pass_time(5000);
	flusher_pass();
	CHECK(image_byte(TEST_LINE + TEST_LINE_BLOCKS) == 2);
	CHECK(image_byte(TEST_LINE) == 0);
}

/*
 * A line that times out skips the rest of its disk for that pass, and then
 * waits behind the others, so that they are written first.
 */
static void
scenario_flush_skip_disk(void)
{
	unsigned n;
	unsigned before;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (n = 0; n < 3; n++)
		put_block(TEST_LINE + n * TEST_LINE_BLOCKS, 0, (uint8_t)(n + 1));
	bad_errno = ETIMEDOUT;
	bad(TEST_LINE, 1);

	pass_time(5000);
	before = write_requests;
	flusher_pass();
	CHECK(write_requests == before + 1);

	pass_time(5000);
	before = write_requests;
	flusher_pass();
	CHECK(write_requests == before + 3);
	CHECK(write_log[(before + 2) % TEST_WRITE_LOG] == TEST_LINE);
	CHECK(image_byte(TEST_LINE + TEST_LINE_BLOCKS) == 2);
	CHECK(image_byte(TEST_LINE + 2 * TEST_LINE_BLOCKS) == 3);
}

/*
 * Bad lines that take a second each use the time for failures of a pass: the
 * next failure leaves their disk, and the pass still writes the line of a
 * second disk dirtied after them.
 */
static void
scenario_flush_other_disk(void)
{
	static uint8_t data[TEST_SECTOR];
	struct io_context context;
	struct disk *other;
	uint64_t far;
	unsigned n;
	unsigned before;

	/* A second disk, whose one line lands in the image past those of the first. */
	other = disk_alloc();
	CHECK(other != NULL);
	kern_strcpy(other->d_name, "sdb");
	other->d_block_size = TEST_SECTOR;
	other->d_block_count = image_bytes / TEST_SECTOR;
	other->d_max_transfer_blocks = 128;
	other->d_ops = &image_ops;
	CHECK(disk_create(other) == 0);
	other->d_flags |= DISK_WRITE_CACHED;

	/* Twenty bad lines and a good one on the first disk, then the other's. */
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (n = 0; n <= 20; n++) {
		put_block(TEST_LINE + n * TEST_LINE_BLOCKS, 0, (uint8_t)(n + 1));
		if (n < 20)
			bad(TEST_LINE + n * TEST_LINE_BLOCKS, 1);
	}
	far = TEST_LINE + 40 * TEST_LINE_BLOCKS;
	kern_memset(data, 77, sizeof(data));
	kern_memset(&context, 0, sizeof(context));
	CHECK(disk_write_context(other, far, 1, data, &context) == 0);
	fail_cost = 1000;

	/* Ten failures of the first disk and then the line of the second. */
	pass_time(5000);
	before = write_requests;
	flusher_pass();
	CHECK(write_requests == before + 11);
	CHECK(image_byte(far) == 77);
	CHECK(image_byte(TEST_LINE + 20 * TEST_LINE_BLOCKS) == 0);
}

/*
 * The failed line of a disk that the pass did not leave keeps its place when
 * the failed lines of the disk it left go behind: the next pass tries it
 * first.
 */
static void
scenario_flush_other_failed(void)
{
	static uint8_t data[TEST_SECTOR];
	struct io_context context;
	struct disk *other;
	uint64_t far;
	unsigned n;
	unsigned before;

	other = disk_alloc();
	CHECK(other != NULL);
	kern_strcpy(other->d_name, "sdb");
	other->d_block_size = TEST_SECTOR;
	other->d_block_count = image_bytes / TEST_SECTOR;
	other->d_max_transfer_blocks = 128;
	other->d_ops = &image_ops;
	CHECK(disk_create(other) == 0);
	other->d_flags |= DISK_WRITE_CACHED;

	/* The second disk's bad line first, then the first disk's lines. */
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	far = TEST_LINE + 40 * TEST_LINE_BLOCKS;
	kern_memset(data, 77, sizeof(data));
	kern_memset(&context, 0, sizeof(context));
	CHECK(disk_write_context(other, far, 1, data, &context) == 0);
	bad(far, 1);
	for (n = 0; n <= 20; n++) {
		put_block(TEST_LINE + n * TEST_LINE_BLOCKS, 0, (uint8_t)(n + 1));
		if (n < 20)
			bad(TEST_LINE + n * TEST_LINE_BLOCKS, 1);
	}
	fail_cost = 1000;

	/* One failure of the second disk and nine of the first fill the time. */
	pass_time(5000);
	before = write_requests;
	flusher_pass();
	CHECK(write_requests == before + 10);

	before = write_requests;
	pass_time(5000);
	flusher_pass();
	CHECK(write_log[before % TEST_WRITE_LOG] == far);
}

/*
 * Many lines of a disk that a pass leaves: the pass moves them all to the end
 * of the dirty list, but only 256 under one hold of its lock, and the next
 * pass begins with the first line not tried.
 */
static void
scenario_flush_hold(void)
{
	unsigned n;
	unsigned before;
	unsigned tried;

	/* Seven hundred bad lines ahead of thirteen hundred good ones. */
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (n = 0; n < 2000; n++) {
		put_block(TEST_LINE + n * TEST_LINE_BLOCKS, 0, (uint8_t)(n % 200 + 1));
		if (n < 700)
			bad(TEST_LINE + n * TEST_LINE_BLOCKS, 1);
	}

	/* The bad ones use the time for failures before the last of them. */
	fail_cost = 20;
	pass_time(5000);
	hold_ticks_most = 0;
	before = write_requests;
	flusher_pass();
	tried = write_requests - before;
	CHECK(tried > 300 && tried < 700);
	CHECK(image_byte(TEST_LINE + 1999 * TEST_LINE_BLOCKS) == 0);
	printf("the longest hold moved %u lines\n", hold_ticks_most);
	CHECK(hold_ticks_most <= 256);

	/* The next pass goes on at the first line not tried, which takes all of its time. */
	fail_cost = 20000;
	pass_time(5000);
	before = write_requests;
	flusher_pass();
	CHECK(write_requests == before + 1);
	CHECK(write_log[before % TEST_WRITE_LOG] == TEST_LINE + tried * TEST_LINE_BLOCKS);

	/* With quick failures the good ones are all written. */
	fail_cost = 0;
	pass_time(5000);
	flusher_pass();
	for (n = 700; n < 2000; n++)
		CHECK(image_byte(TEST_LINE + n * TEST_LINE_BLOCKS) == n % 200 + 1);
	CHECK(hold_ticks_most <= 256);
}

/* Drops the lines the walk of scenario_flush_hold_gone() stands at and ends at. */
static void
drop_walked_lines(void)
{
	CHECK(buf_invalidate(volume_disk, TEST_LINE + 250 * TEST_LINE_BLOCKS,
	    20 * TEST_LINE_BLOCKS, BUF_INVALIDATE_DISCARD) == 0);
	CHECK(buf_invalidate(volume_disk, TEST_LINE + 690 * TEST_LINE_BLOCKS,
	    10 * TEST_LINE_BLOCKS, BUF_INVALIDATE_DISCARD) == 0);
}

/*
 * The pass lets the lock go while it moves the failed lines behind the
 * others.  The line it would go to next and the last one it would go to are
 * dropped then; it moves the rest, and the next pass begins with the first
 * line not tried.
 */
static void
scenario_flush_hold_gone(void)
{
	unsigned n;
	unsigned before;
	unsigned tried;

	/* Fewer than 256 lines are left not tried, so the first long hold is among the failed ones. */
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (n = 0; n < 700; n++) {
		put_block(TEST_LINE + n * TEST_LINE_BLOCKS, 0, (uint8_t)(n % 200 + 1));
		if (n < 600)
			bad(TEST_LINE + n * TEST_LINE_BLOCKS, 1);
	}
	fail_cost = 20;
	pass_time(5000);
	before = write_requests;
	hold_hook_ticks = 256;
	hold_hook = drop_walked_lines;
	flusher_pass();
	tried = write_requests - before;
	CHECK(tried > 450 && tried < 600);
	CHECK(hold_hook == NULL);

	/* The next pass goes on at the first line not tried, which takes all of its time. */
	fail_cost = 20000;
	pass_time(5000);
	before = write_requests;
	flusher_pass();
	CHECK(write_requests == before + 1);
	CHECK(write_log[before % TEST_WRITE_LOG] == TEST_LINE + tried * TEST_LINE_BLOCKS);

	/* The good lines are written, but for those dropped. */
	fail_cost = 0;
	pass_time(5000);
	flusher_pass();
	for (n = 600; n < 690; n++)
		CHECK(image_byte(TEST_LINE + n * TEST_LINE_BLOCKS) == n % 200 + 1);
	for (n = 690; n < 700; n++)
		CHECK(image_byte(TEST_LINE + n * TEST_LINE_BLOCKS) == 0);
}

/*
 * A failure met by a sync that began less than five seconds after the last
 * counted one is not counted; one that began five seconds after it is.
 */
static void
scenario_spacing(void)
{
	unsigned failures;
	uint64_t failed_at;

	failures = 0;
	failed_at = 0;
	CHECK(disk_failure_next(&failures, &failed_at, clock_ticks()) == 0);
	CHECK(failures == 1);
	CHECK(disk_failure_next(&failures, &failed_at, failed_at + 4999U) == 0);
	CHECK(failures == 1);
	CHECK(disk_failure_next(&failures, &failed_at, failed_at + 5000U) == 0);
	CHECK(failures == 2);
	CHECK(disk_failure_next(&failures, &failed_at, failed_at + 5000U) == 1);
	CHECK(failures == 0);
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
 * A claim comes and goes while a line cannot be written for another block:
 * the bytes the claim's owner put on the disk stay there, whether the cache
 * only read the block before or waited to write it, and are what is read
 * afterwards, and what others wrote in the line still reaches the disk.
 */
static void
claim_gone(void)
{
	static uint8_t data[TEST_SECTOR];
	unsigned waiting;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (waiting = 0; waiting < 2; waiting++) {
		kern_memset(image + 802 * TEST_SECTOR, 0, TEST_SECTOR);
		if (waiting)
			put_block(802, 0, 0x5a);
		put_block(800, 0, (uint8_t)(11 + waiting));
		put_block(804, 0, (uint8_t)(21 + waiting));
		put_block(808, 0, (uint8_t)(31 + waiting));
		claimed_block = 802;
		bad(800, 1);
		CHECK(disk_sync(volume_disk) == bad_errno);

		/* The owner writes its block straight to the disk and lets go. */
		kern_memset(image + 802 * TEST_SECTOR, 0x77, TEST_SECTOR);
		claimed_block = UINT64_MAX;

		/* The line fails once more, then its other blocks can be written. */
		CHECK(disk_sync(volume_disk) == bad_errno);
		CHECK(image_byte(802) == 0x77);
		bad(800, 0);
		put_block(805, 0, (uint8_t)(41 + waiting));
		put_block(808, 0, (uint8_t)(51 + waiting));
		CHECK(disk_sync(volume_disk) == 0);
		CHECK(image_byte(802) == 0x77);
		CHECK(image_byte(800) == 11 + waiting && image_byte(804) == 21 + waiting);
		CHECK(image_byte(805) == 41 + waiting && image_byte(808) == 51 + waiting);
		CHECK(!buf_range_dirty(volume_disk, 800, TEST_LINE_BLOCKS));
		CHECK(disk_read(volume_disk, 802, 1, data) == 0 && data[0] == 0x77);

		/* The line is an ordinary one again, written whole. */
		put_block(805, 0, 0x33);
		CHECK(disk_sync(volume_disk) == 0 && image_byte(805) == 0x33);
		CHECK(write_log[(write_requests - 1U) % TEST_WRITE_LOG] == TEST_LINE);
	}
}

/* The line is written by itself. */
static void
scenario_claim_gone(void)
{
	claim_gone();
}

/* The line may be written together with its neighbours. */
static void
scenario_claim_gone_vector(void)
{
	volume_disk->d_flags |= DISK_PAGE_VECTOR;
	claim_gone();
}

/* The write ends at the bad block, before the claimed one is reached. */
static void
scenario_claim_gone_error(void)
{
	bad_errno = ETIMEDOUT;
	claim_gone();
}

/* The claim is seen when the line's write begins, and is gone when its blocks are looked at. */
static void
scenario_claim_going(void)
{
	static uint8_t data[TEST_SECTOR];

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(804, 0, 21);
	claimed_block = 802;
	claim_answers = 1;
	kern_memset(image + 802 * TEST_SECTOR, 0x77, TEST_SECTOR);
	CHECK(disk_sync(volume_disk) == 0);
	CHECK(claimed_block == UINT64_MAX);
	CHECK(image_byte(802) == 0x77 && image_byte(804) == 21);
	CHECK(disk_read(volume_disk, 802, 1, data) == 0 && data[0] == 0x77);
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

/* Makes a partition of volume_disk that writes through the cache as it does. */
static struct disk *
partition(
	const char *name,
	uint64_t offset,
	uint64_t count)
{
	struct disk *part;

	part = disk_alloc();
	CHECK(part != NULL);
	kern_strcpy(part->d_name, name);
	part->d_block_size = TEST_SECTOR;
	part->d_block_count = count;
	part->d_max_transfer_blocks = 128;
	part->d_ops = volume_disk->d_ops;
	part->d_parent = volume_disk;
	part->d_parent_offset = offset;
	CHECK(disk_create(part) == 0);
	part->d_flags |= DISK_WRITE_CACHED;
	return part;
}

/* One sync of a disk, some seconds after the last; what it learnt is left in learnt. */
static int
sync_of(
	struct disk *disk)
{
	int error;

	pass_time(5000);
	kern_memset(&learnt, 0, sizeof(learnt));
	learnt.started = clock_ticks();
	error = disk_sync_counted(disk, &learnt);
	printf("sync %s %d content %d used up %d lost %u\n", disk->d_name, error, learnt.content_error,
	    learnt.used_up, learnt.lost_count);
	return error;
}

/* Writes one block of a disk, by its number on that disk, for an owner. */
static void
put_on(
	struct disk *disk,
	uint64_t block,
	uint64_t owner,
	uint8_t value)
{
	static uint8_t data[TEST_SECTOR];
	struct io_context context;

	kern_memset(data, value, sizeof(data));
	kern_memset(&context, 0, sizeof(context));
	context.content_owner = owner;
	CHECK(disk_write_context(disk, block, 1, data, &context) == 0);
}

/*
 * Two partitions share the line at block 800 of the disk under them.  The
 * own one has own_block and the other one the block after it on its side
 * and the one after that; bad blocks of the other are its own to judge.
 */
static void
shared_line(
	uint64_t own_offset,
	uint64_t own_count,
	uint64_t other_offset,
	uint64_t other_count,
	uint64_t own_block)
{
	struct disk_tries tries;
	struct disk *other;
	struct disk *own;
	uint64_t content;
	uint64_t meta;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	own = partition("sda1", own_offset, own_count);
	other = partition("sda2", other_offset, other_count);
	meta = own_block < 804 ? 805 : 801;
	content = meta + 1;

	/* The other's bad metadata is not the own partition's failure. */
	put_on(own, own_block - own_offset, 0, 31);
	put_on(other, meta - other_offset, 0, 32);
	bad(meta, 1);
	for (n = 0; n < 3; n++) {
		CHECK(sync_of(own) == 0 && learnt.used_up == 0 && learnt.content_error == 0);
		CHECK(image_byte(own_block) == 31);
		CHECK(sync_of(other) == EIO && learnt.used_up == (n == 2 ? EIO : 0));
	}
	bad(meta, 0);
	CHECK(sync_of(other) == 0 && image_byte(meta) == 32);

	/* Its bad content is given up by its own syncs, under its own number. */
	put_on(own, own_block - own_offset, 0, 35);
	put_on(other, content - other_offset, 6, 33);
	bad(content, 1);
	for (n = 0; n < 3; n++) {
		CHECK(sync_of(own) == 0 && learnt.content_error == 0 && learnt.lost_count == 0);
		CHECK(image_byte(own_block) == 35);
		CHECK(sync_of(other) == 0 && learnt.content_error == EIO && learnt.lost_count == (n == 2));
	}
	CHECK(learnt.lost[0].block == content && learnt.lost[0].owner == 6);
	bad(content, 0);

	/* What the own partition gives up does not count against the other's content. */
	put_on(own, own_block - own_offset, 5, 37);
	put_on(other, content - other_offset, 6, 38);
	bad(own_block, 1);
	bad(content, 1);
	for (n = 0; n < 3; n++)
		CHECK(sync_of(own) == 0 && learnt.lost_count == (n == 2));
	CHECK(sync_of(other) == 0 && learnt.content_error == EIO && learnt.lost_count == 0);
	bad(own_block, 0);
	bad(content, 0);
	CHECK(sync_of(other) == 0 && image_byte(content) == 38);

	/* A plain sync tries first only a line whose metadata of its own failed. */
	put_on(own, own_block - own_offset, 5, 39);
	put_on(other, meta - other_offset, 0, 41);
	bad(own_block, 1);
	bad(meta, 1);
	pass_time(5000);
	CHECK(buf_sync(own) == EIO);
	CHECK(own->d_sync_suspect == 0);
	bad(own_block, 0);
	bad(meta, 0);
	CHECK(sync_of(own) == 0 && image_byte(meta) == 41 && image_byte(own_block) == 39);
	put_on(other, meta - other_offset, 0, 32);
	CHECK(sync_of(other) == 0);

	/* The pass beneath the cache judges the disk's own blocks too. */
	put_on(own, own_block - own_offset, 5, 36);
	put_on(other, meta - other_offset, 0, 40);
	bad(own_block, 1);
	bad(meta, 1);
	pass_time(5000);
	kern_memset(&tries, 0, sizeof(tries));
	tries.started = clock_ticks();
	CHECK(buf_write_unjournaled_counted(own, &tries) == 0);
	CHECK(tries.content_error == EIO && tries.used_up == 0);
	CHECK(image_byte(meta) == 32);
}

/* A partition that begins inside a line shares it with the one before it. */
static void
scenario_part_start(void)
{
	shared_line(804, 1000, 0, 804, 805);
}

/* A partition that ends inside a line shares it with the one behind it. */
static void
scenario_part_end(void)
{
	shared_line(0, 804, 804, 1000, 801);
}

/*
 * On a disk that takes page lists, a bad line costs the rest of its run
 * once, one line at a time; the next sync writes the others together again.
 */
static void
scenario_cluster_after_bad(void)
{
	static uint8_t data[2048 * TEST_SECTOR];
	unsigned count;
	unsigned round;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED | DISK_PAGE_VECTOR;
	for (round = 0; round < 3; round++) {
		kern_memset(data, 3 + round, sizeof(data));
		if (round == 1)
			bad(8192 + 100 * TEST_LINE_BLOCKS, 1);
		for (n = 0; n < 4; n++)
			CHECK(disk_write(volume_disk, 8192 + n * 2048U, 2048, data) == 0);
		count = write_requests;
		CHECK(disk_sync(volume_disk) == (round == 0 ? 0 : EIO));
		printf("round %u: %u writes\n", round, write_requests - count);
		CHECK(image_byte(8192) == 3 + round && image_byte(16383) == 3 + round);

		/*
		 * 4 MiB at 64 KiB a request.  The sync that first meets the bad
		 * line writes the rest of its run of up to 256 lines one at a
		 * time; the next one only keeps the bad line apart.
		 */
		if (round == 0)
			CHECK(write_requests - count == 64);
		else if (round == 1)
			CHECK(write_requests - count <= 64 + 256);
		else
			CHECK(write_requests - count <= 64 + 16);
	}
}

/* A line a journal holds is not met, so it stays the one to be tried first. */
static void
scenario_suspect_pinned(void)
{
	static uint8_t data[TEST_SECTOR];
	struct disk_tries tries;
	unsigned count;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(2400, 0, 1);
	bad(2400, 1);
	CHECK(one_sync() == EIO);
	CHECK(volume_disk->d_sync_suspect == 2401);

	CHECK(buf_write_pinned(volume_disk, 2401, 1, data, 7) == 0);
	pass_time(5000);
	kern_memset(&tries, 0, sizeof(tries));
	tries.started = clock_ticks();
	CHECK(buf_sync_counted(volume_disk, &tries) == 0);
	CHECK(volume_disk->d_sync_suspect == 2401);
	CHECK(buf_unpin(volume_disk, 2401, 1, 7, NULL) == 0);

	put_block(1600, 0, 2);
	count = write_requests;
	CHECK(one_sync() == EIO);
	CHECK(write_log[count % TEST_WRITE_LOG] == 2400);
}

/* A plain sync cut among lines that could be written after all still says it was cut. */
static void
scenario_null_cut(void)
{
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (n = 0; n < 6; n++) {
		put_block(1600 + n * TEST_LINE_BLOCKS, 0, (uint8_t)(n + 1));
		bad(1601 + n * TEST_LINE_BLOCKS, 1);
	}
	fail_cost = 6000;
	CHECK(buf_sync(volume_disk) == EIO);
	CHECK(image_byte(1600) == 1 && image_byte(1640) != 6);
	for (n = 0; n < 6 && buf_sync(volume_disk) != 0; n++)
		continue;
	CHECK(buf_sync(volume_disk) == 0);
	for (n = 0; n < 6; n++)
		CHECK(image_byte(1600 + n * TEST_LINE_BLOCKS) == n + 1);
}

/* A sync leaves a pinned line alone, and content kept for want of its file is never given up. */
static void
scenario_keep_content(void)
{
	static uint8_t data[TEST_SECTOR];
	struct disk_tries tries;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	kern_memset(data, 0x66, sizeof(data));
	CHECK(buf_write_pinned(volume_disk, 1600, 1, data, 7) == 0);
	CHECK(one_sync() == 0 && image_byte(1600) != 0x66);
	CHECK(buf_unpin(volume_disk, 1600, 1, 7, NULL) == 0);
	CHECK(one_sync() == 0 && image_byte(1600) == 0x66);

	put_block(800, 5, 1);
	bad(800, 1);
	for (n = 0; n < 6; n++) {
		pass_time(5000);
		kern_memset(&tries, 0, sizeof(tries));
		tries.started = clock_ticks();
		tries.keep_content = 1;
		CHECK(disk_sync_counted(volume_disk, &tries) == 0);
		CHECK(tries.content_error == EIO && tries.lost_count == 0 && tries.used_up == 0);
	}
	bad(800, 0);
	CHECK(one_sync() == 0 && image_byte(800) == 1);
}

/* A line given up whole is read from the disk again. */
static void
scenario_whole_lost(void)
{
	static uint8_t data[TEST_SECTOR];
	uint8_t old;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	old = image_byte(803);
	CHECK(old != 0xa5);
	for (n = 0; n < TEST_LINE_BLOCKS; n++) {
		put_block(800 + n, 5, 0xa5);
		bad(800 + n, 1);
	}
	for (n = 0; n < 3; n++)
		CHECK(one_sync() == 0);
	CHECK(learnt.lost_count == 1 && learnt.lost[0].count == TEST_LINE_BLOCKS);
	CHECK(disk_read(volume_disk, 803, 1, data) == 0 && data[0] == old);
}

/* Three files in a line: the third is told as nobody in particular, and the second keeps its number. */
static void
scenario_third_owner(void)
{
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(800, 5, 1);
	put_block(802, 6, 2);
	put_block(804, 7, 3);
	bad(800, 1);
	bad(802, 1);
	bad(804, 1);
	for (n = 0; n < 3; n++)
		CHECK(one_sync() == 0);
	CHECK(learnt.lost_count == 3);
	for (n = 0; n < learnt.lost_count; n++)
		CHECK(learnt.lost[n].owner == (learnt.lost[n].block == 802 ? 6 : IO_CONTENT_UNKNOWN));
}

/*
 * The errors that say nothing of the bytes are not counted and end a pass at
 * once, and a flush that succeeds starts the count of flushes over.
 */
static void
scenario_error_counts(void)
{
	static const int passing[] = { EROFS, ENXIO, ENOMEM, EBUSY, ETIMEDOUT };
	unsigned count;
	unsigned k;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(800, 0, 1);
	put_block(1600, 0, 2);
	for (k = 0; k < sizeof(passing) / sizeof(passing[0]); k++) {
		for (n = 0; n < 4; n++) {
			count = write_requests;
			write_error = passing[k];
			CHECK(one_sync() == passing[k] && learnt.used_up == 0);
			CHECK(write_requests == count + 1);
		}
	}
	write_error = 0;
	CHECK(one_sync() == 0);
	flush_error = EIO;
	CHECK(one_sync() == EIO && learnt.used_up == 0);
	CHECK(one_sync() == EIO && learnt.used_up == 0);
	flush_error = 0;
	CHECK(one_sync() == 0);
	flush_error = EIO;
	CHECK(one_sync() == EIO && learnt.used_up == 0);
	CHECK(one_sync() == EIO && learnt.used_up == 0);
	CHECK(one_sync() == EIO && learnt.used_up == EIO);
	flush_error = 0;
}

/* Whole lines written together carry their file's number, written through or delayed. */
static void
scenario_line_runs(void)
{
	static uint8_t data[16 * TEST_SECTOR];
	struct io_context context;
	unsigned round;
	unsigned n;
	int error;

	for (round = 0; round < 2; round++) {
		if (round == 1)
			volume_disk->d_flags |= DISK_WRITE_CACHED;
		kern_memset(data, 9 + round, sizeof(data));
		kern_memset(&context, 0, sizeof(context));
		context.content_owner = 5;
		bad(801, 1);
		error = disk_write_context(volume_disk, 800, 16, data, &context);
		CHECK(error == (round == 0 ? EIO : 0));
		for (n = 0; n < 3; n++)
			CHECK(one_sync() == 0 && learnt.content_error == EIO && learnt.used_up == 0);
		CHECK(learnt.lost_count == 1 && learnt.lost[0].owner == 5);
		CHECK(learnt.lost[0].block == 801 && learnt.lost[0].count == 1);
		CHECK(image_byte(800) == 9 + round && image_byte(815) == 9 + round);
		bad(801, 0);
	}
}

/* What other operations answered while a line was being written apart. */
static int answers[5];

/* Reads and writes another line, and tries to drop, reclaim and unpin this one. */
static void
meanwhile(void)
{
	static uint8_t data[TEST_SECTOR];

	answers[0] = disk_read(volume_disk, 1600, 1, data);
	answers[1] = put_answer(1600, 0, 55);
	answers[2] = buf_invalidate(volume_disk, 800, 1, BUF_INVALIDATE_DISCARD);
	answers[3] = (int)buf_reclaim(1U << 20, 0);
	answers[4] = buf_unpin(volume_disk, 804, 1, 7, NULL);
}

/*
 * Other operations meet a line while it is written again block by block: it
 * cannot be dropped, and everything written still reaches the disk.
 */
static void
scenario_meanwhile(void)
{
	static uint8_t data[TEST_SECTOR];
	unsigned at;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	kern_memset(data, 0x44, sizeof(data));
	for (at = 0; at < 6; at++) {
		put_block(800, 0, (uint8_t)(100 + at));
		put_block(801, 0, (uint8_t)(110 + at));
		put_block(803, 6, (uint8_t)(120 + at));
		CHECK(buf_write_pinned(volume_disk, 804, 1, data, 7) == 0);
		bad(800, 1);
		during_write = meanwhile;
		(void)buf_write_unjournaled(volume_disk);
		printf("read %d write %d discard %d reclaimed %d unpin %d\n", answers[0], answers[1], answers[2],
		    answers[3], answers[4]);
		CHECK(answers[0] == 0 && answers[1] == 0 && answers[2] == EBUSY && answers[4] == 0);
		CHECK(buf_range_dirty(volume_disk, 800, TEST_LINE_BLOCKS));
		bad(800, 0);
		CHECK(disk_sync(volume_disk) == 0);
		CHECK(image_byte(800) == 100 + at && image_byte(801) == 110 + at && image_byte(803) == 120 + at);
		CHECK(image_byte(804) == 0x44);
		CHECK(image_byte(1600) == 55);
	}
}

/* The owner of a claim writes its block straight to the disk. */
static void
owner_writes(
	uint64_t block)
{
	kern_memset(image + block * TEST_SECTOR, 0x77, TEST_SECTOR);
}

/* The rest of a line beside a claimed block stays readable and writable after a block is given up, and the claimed one is read anew. */
static void
scenario_claim_lose(void)
{
	static uint8_t data[TEST_SECTOR];
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(801, 0, 12);
	CHECK(one_sync() == 0);
	put_block(800, 5, 11);
	claimed_block = 805;
	bad(800, 1);
	bad_reads = 1;

	/* The owner of the claim writes its block while the line keeps failing. */
	for (n = 0; n < 3; n++) {
		CHECK(one_sync() == 0 && learnt.content_error == EIO);

		/* Writes it between the second sync and the last. */
		if (n == 1)
			owner_writes(805);
	}

	/* One block is given up; the rest of the line is still usable. */
	CHECK(learnt.lost_count == 1);
	claimed_block = UINT64_MAX;
	CHECK(disk_read(volume_disk, 801, 1, data) == 0 && data[0] == 12);
	CHECK(disk_read(volume_disk, 805, 1, data) == 0 && data[0] == 0x77);
	CHECK(disk_write(volume_disk, 801, 1, data) == 0);
	CHECK(one_sync() == 0 && image_byte(801) == 0x77 && image_byte(805) == 0x77);
}

/* A claimed block that cannot be read is not answered from the old copy. */
static void
scenario_claim_lose_unread(void)
{
	static uint8_t data[TEST_SECTOR];
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(800, 5, 11);
	claimed_block = 805;
	bad(800, 1);
	bad(805, 1);
	bad_reads = 1;

	/* Gives the bad block up after three syncs. */
	for (n = 0; n < 3; n++)
		CHECK(one_sync() == 0 && learnt.content_error == EIO);
	CHECK(learnt.lost_count == 1);
	claimed_block = UINT64_MAX;
	CHECK(disk_read(volume_disk, 805, 1, data) == EIO);
}

/* A block written again once its claim is gone is the line's own: when it is given up the rest stays readable. */
static void
scenario_claim_rewritten(void)
{
	static uint8_t data[TEST_SECTOR];
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(801, 0, 12);
	CHECK(one_sync() == 0);
	put_block(800, 0, 11);
	claimed_block = 802;
	bad(800, 1);
	CHECK(disk_sync(volume_disk) == EIO);
	claimed_block = UINT64_MAX;
	bad(800, 0);
	put_block(802, 5, 13);
	bad(802, 1);
	bad_reads = 1;

	/* Gives the rewritten block up after three syncs. */
	for (n = 0; n < 3; n++)
		CHECK(one_sync() == 0 && learnt.content_error == EIO);
	CHECK(learnt.lost_count == 1 && learnt.lost[0].block == 802);
	CHECK(disk_read(volume_disk, 801, 1, data) == 0 && data[0] == 12);
}

/* A line marked by the pass of the unjournaled blocks joins no run of lines. */
static void
scenario_claim_cluster(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED | DISK_PAGE_VECTOR;
	put_block(800, 0, 11);
	put_block(802, 0, 0x5a);
	put_block(808, 0, 31);
	claimed_block = 802;
	bad(800, 1);
	CHECK(buf_write_unjournaled(volume_disk) == EIO);
	owner_writes(802);
	claimed_block = UINT64_MAX;
	bad(800, 0);
	put_block(809, 0, 32);
	CHECK(disk_sync(volume_disk) == 0);
	CHECK(image_byte(802) == 0x77);
	CHECK(image_byte(800) == 11 && image_byte(808) == 31 && image_byte(809) == 32);
}

/* A claim that comes and goes while a journal holds the line is seen by the pass of the unjournaled blocks. */
static void
scenario_claim_pinned(void)
{
	static uint8_t data[TEST_SECTOR];
	unsigned waiting;

	volume_disk->d_flags |= DISK_WRITE_CACHED;

	/* With and without a block that waits in the part that is claimed. */
	for (waiting = 0; waiting < 2; waiting++) {
		kern_memset(data, 61 + (int)waiting, sizeof(data));
		put_block(803, 0, (uint8_t)(51 + waiting));

		/* Leaves the claimed block waiting on the second round. */
		if (waiting)
			put_block(802, 0, 0x5a);
		CHECK(buf_write_pinned(volume_disk, 804, 1, data, 7) == 0);
		claimed_block = 802;
		CHECK(buf_write_unjournaled(volume_disk) == 0);
		CHECK(image_byte(803) == 51 + waiting && image_byte(804) != 61 + waiting);
		owner_writes(802);
		claimed_block = UINT64_MAX;
		CHECK(buf_unpin(volume_disk, 804, 1, 7, NULL) == 0);
		CHECK(disk_sync(volume_disk) == 0);
		CHECK(image_byte(802) == 0x77 && image_byte(804) == 61 + waiting);
	}

	/* What the journal pinned in a claimed block is still written home. */
	kern_memset(data, 71, sizeof(data));
	put_block(803, 0, 53);
	CHECK(buf_write_pinned(volume_disk, 802, 1, data, 8) == 0);
	claimed_block = 802;
	CHECK(buf_write_unjournaled(volume_disk) == 0);
	claimed_block = UINT64_MAX;
	CHECK(buf_unpin(volume_disk, 802, 1, 8, NULL) == 0);
	CHECK(disk_sync(volume_disk) == 0 && image_byte(802) == 71);
}

/* Only the claimed block of a run is left out by the pass of the unjournaled blocks. */
static void
scenario_claim_run(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(801, 4, 0x59);
	put_block(802, 5, 0x5a);
	put_block(803, 6, 0x5b);
	claimed_block = 802;
	CHECK(buf_write_unjournaled(volume_disk) == 0);
	CHECK(image_byte(801) == 0x59 && image_byte(803) == 0x5b);
	CHECK(image_byte(802) != 0x5a && !claimed_written);
}

/*
 * One partition's bad content and the other's bad metadata share a line, and
 * their syncs alternate: each kind still comes to its third failure.
 */
static void
scenario_count_apart(void)
{
	struct disk *other;
	struct disk *own;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	own = partition("sda1", 804, 1000);
	other = partition("sda2", 0, 804);
	put_on(own, 1, 5, 11);
	put_on(other, 801, 0, 22);
	bad(805, 1);
	bad(801, 1);

	for (n = 0; n < 3; n++) {
		CHECK(sync_of(own) == 0 && learnt.content_error == EIO && learnt.used_up == 0);
		CHECK(learnt.lost_count == (n == 2));
		CHECK(sync_of(other) == EIO && learnt.used_up == (n == 2 ? EIO : 0));
	}
}

/*
 * Content, and metadata a journal wrote home, are bad in one line of one
 * volume: its three steps count each kind by itself.
 */
static void
scenario_count_journaled(void)
{
	static uint8_t data[TEST_SECTOR];
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(800, 5, 11);
	kern_memset(data, 0x22, sizeof(data));
	CHECK(buf_write_pinned(volume_disk, 801, 1, data, 7) == 0);
	CHECK(buf_unpin(volume_disk, 801, 1, 7, NULL) == 0);
	bad(800, 1);
	bad(801, 1);

	for (n = 0; n < 3; n++) {
		three_steps();
		CHECK(learnt.lost_count == (n == 2));
		CHECK(learnt.used_up == (n == 2 ? EIO : 0));
	}
	CHECK(learnt.lost[0].block == 800);
}

/*
 * Metadata that failed twice is written, then the content of its line fails,
 * and the metadata written again fails once: the two failures before the write
 * no longer count.
 */
static void
scenario_count_reset(void)
{
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(801, 0, 11);
	bad(801, 1);
	for (n = 0; n < 2; n++)
		CHECK(one_sync() == EIO && learnt.used_up == 0);

	/* The metadata goes to the disk while content beside it fails. */
	bad(801, 0);
	put_block(800, 5, 12);
	bad(800, 1);
	CHECK(one_sync() == 0 && learnt.content_error == EIO && learnt.used_up == 0);
	CHECK(image_byte(801) == 11);

	/* A new failure of the metadata is its first. */
	bad(801, 1);
	put_block(801, 0, 13);
	CHECK(one_sync() == EIO && learnt.used_up == 0);
}

/* Mounts the volume on /vol. */
static void
volume_mount(
	int flags)
{
	struct fat_mount_args args;
	struct path directory;

	/* Names the disk the volume is on. */
	kern_memset(&args, 0, sizeof(args));
	args.fspec = "sda";
	if (partition_shift != 0)
		args.fspec = "sda1";

	/* Mounts it in the root of the namespace. */
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	ANSWER(mount_at("ufs", &directory, "vol", flags, &args, &volume), 0);
	path_release(&directory);
}

/* Makes a directory in another; the caller releases it, or gives no place for it. */
static void
make_directory(
	struct inode *parent,
	const char *name,
	struct inode **made)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *directory;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_DIR, 0755, 0, 0, 0, &request) == 0);
	ANSWER(inode_mkdir(parent, &component, &request, &directory), 0);

	/* The caller that keeps it releases it. */
	if (made != NULL) {
		*made = directory;
		return;
	}
	inode_release(directory);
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

/* Writes a small file's bytes as the page cache's write-back does, and answers what the write did. */
static int
small_write(
	struct inode *inode,
	unsigned bytes,
	uint8_t value)
{
	static uint8_t data[8192];
	struct file file;
	ssize_t count;

	CHECK(bytes <= sizeof(data));
	kern_memset(data, value, sizeof(data));
	kern_memset(&file, 0, sizeof(file));
	file.f_inode = inode;
	file.f_ops = inode->i_fop;
	count = file.f_ops->pwrite(&file, data, bytes, 0);
	if (count < 0)
		return (int)-count;
	CHECK(count == (ssize_t)bytes);
	return 0;
}

/* The whole free blocks of the volume, as statvfs(2) counts them. */
static uint64_t
volume_free_blocks(void)
{
	struct statvfs state;

	kern_memset(&state, 0, sizeof(state));
	ANSWER(mount_statvfs(volume, &state), 0);
	return state.f_bfree * state.f_frsize / state.f_bsize;
}

/* How many sectors one block of the volume has. */
static uint64_t
volume_block_sectors(void)
{
	struct statvfs state;

	kern_memset(&state, 0, sizeof(state));
	ANSWER(mount_statvfs(volume, &state), 0);
	return state.f_bsize / TEST_SECTOR;
}

/* Makes a file of some bytes in the volume's root. */
static struct inode *
small_file(
	const char *name,
	unsigned bytes,
	uint8_t value)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	ANSWER(inode_create(volume->m_root, &component, &request, &made), 0);
	ANSWER(small_write(made, bytes, value), 0);
	return made;
}

/* The volume's sector where a small file's bytes are, which the buffer cache writes. */
static uint64_t
small_sector(
	struct inode *inode,
	unsigned bytes)
{
	struct inode_data_extent extent;

	CHECK(inode->i_op->data_map(inode, 0, bytes, INODE_DATA_READ, NULL, &extent) == 0);
	CHECK(extent.kind == INODE_DATA_MAPPED);
	CHECK((extent.flags & INODE_DATA_SHARED_LINE) != 0);
	return extent.sector;
}

/* The first volume sector that begins four sectors of one value. */
static uint64_t
find_value(
	uint8_t value)
{
	uint64_t sector;
	unsigned n;

	for (sector = 200; sector < image_bytes / TEST_SECTOR; sector++) {
		for (n = 0; n < 4 * TEST_SECTOR; n++) {
			if (image[sector * TEST_SECTOR + n] != value)
				break;
		}
		if (n == 4 * TEST_SECTOR)
			return sector;
	}
	CHECK(!"the value is on the disk");
	return 0;
}

/* Calls the kernel's fsync on an inode, through a description of its own. */
static int
fsync_inode(
	struct inode *inode)
{
	static struct file file;
	int error;

	kern_memset(&file, 0, sizeof(file));
	file.f_inode = inode;
	file.f_vm_inode = inode;
	file.f_ops = inode->i_fop;
	error = file_fsync(&file);
	return error;
}

/*
 * A file without a name whose blocks cannot be freed for want of memory, on a
 * volume without a journal: the volume is not marked clean, and the next
 * mount gives the file's room back.
 */
static void
scenario_reclaim_short(void)
{
	reclaim_short(MOUNT_NO_JOURNAL);
}

/* The same on a volume that writes through. */
static void
scenario_reclaim_short_through(void)
{
	reclaim_short(MOUNT_NO_JOURNAL | MOUNT_WRITE_THROUGH);
}

/* Lets go of an unlinked file while memory is short, and counts the room before and after. */
static void
reclaim_short(
	int flags)
{
	struct componentname component;
	struct inode *file;
	uint64_t blocks;
	uint64_t files;
	uint64_t blocks_after;
	uint64_t files_after;

	/* A file with blocks, without a name and open. */
	volume_mount(flags);
	volume_room(&blocks, &files);
	file = small_file("a", 8000, 1);
	ANSWER(mount_sync_all(), 0);
	component.cn_nameptr = "a";
	component.cn_namelen = 1;
	component.cn_flags = 0;
	ANSWER(inode_unlink(volume->m_root, &component), 0);
	ANSWER(mount_sync_all(), 0);

	/* The last close finds neither memory nor what it needs in the cache. */
	ANSWER(buf_invalidate_disk(volume_disk, 0), 0);
	heap_refuse = 1;
	line_refuse = 1;
	inode_release(file);
	heap_refuse = 0;
	line_refuse = 0;
	volume_room(&blocks_after, &files_after);
	CHECK(files_after == files - 1U);

	/* The unmount does not say that the volume is clean. */
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(image[TEST_CLEAN_MARK] == 0);

	/* The next mount frees the file. */
	volume_mount(flags);
	volume_room(&blocks_after, &files_after);
	CHECK(blocks_after == blocks);
	CHECK(files_after == files);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(image[TEST_CLEAN_MARK] != 0);
}

/* The free blocks and inodes of the volume. */
static void
volume_room(
	uint64_t *blocks,
	uint64_t *files)
{
	struct statvfs status;

	kern_memset(&status, 0, sizeof(status));
	ANSWER(mount_statvfs(volume, &status), 0);
	printf("%llu blocks and %llu inodes free\n",
	    (unsigned long long)status.f_bfree, (unsigned long long)status.f_ffree);
	*blocks = status.f_bfree;
	*files = status.f_ffree;
}

/*
 * A bad sector under a small file's old bytes: three syncs fail while the
 * other file's bytes go, then the sector is given up, the file is told and
 * the volume goes on.
 */
static void
scenario_tail_bad(void)
{
	struct inode *a;
	struct inode *b;
	uint64_t sa;
	uint64_t sb;
	unsigned n;

	volume_mount(0);
	a = small_file("a", 3000, 1);
	b = small_file("b", 3000, 1);
	ANSWER(mount_sync_all(), 0);
	sa = small_sector(a, 3000);
	sb = small_sector(b, 3000);
	ANSWER(small_write(a, 3000, 2), 0);
	ANSWER(small_write(b, 3000, 2), 0);
	bad(sa + 1, 1);
	for (n = 0; n < 3; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
		CHECK(image_byte(sb) == 2 && image_byte(sa) == 2);
	}
	pass_time(5000);
	make_directory(volume->m_root, "later", NULL);
	ANSWER(mount_sync_all(), 0);
	ANSWER(fsync_inode(b), 0);
	ANSWER(fsync_inode(a), EIO);
	CHECK(stops_said == 0);
	inode_release(a);
	inode_release(b);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	CHECK(have_directory("later"));
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * On a volume that writes through, the bad sector of one file fails no
 * change of another: barriers do not count the content they cannot write,
 * and three syncs give it up.
 */
static void
scenario_through_bad(void)
{
	struct inode *a;
	struct inode *b;
	struct inode *cut[3];
	char name[3];
	uint64_t sa;
	unsigned n;

	volume_mount(MOUNT_NO_JOURNAL | MOUNT_WRITE_THROUGH);
	a = small_file("a", 3000, 1);
	name[0] = 'x';
	name[2] = 0;
	for (n = 0; n < 3; n++) {
		name[1] = (char)('a' + n);
		cut[n] = small_file(name, 3000, (uint8_t)(100 + n));
	}
	ANSWER(mount_sync_all(), 0);
	sa = find_value(1);
	bad(sa + 1, 1);
	ANSWER(small_write(a, 3000, 2), EIO);

	/* Other changes go on. */
	make_directory(volume->m_root, "d", NULL);
	b = small_file("b", 3000, 3);

	/* Changes that need a barrier, apart in time: each barrier meets the line again. */
	for (n = 0; n < 3; n++) {
		pass_time(5000);
		ANSWER(cut[n]->i_op->truncate(cut[n], 0), 0);
	}
	make_directory(volume->m_root, "d2", NULL);

	/* The syncs still see all of the content: no barrier gave it up. */
	for (n = 0; n < 3; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}
	ANSWER(mount_sync_all(), 0);
	make_directory(volume->m_root, "e", NULL);
	ANSWER(fsync_inode(a), EIO);
	inode_release(a);
	inode_release(b);
	for (n = 0; n < 3; n++)
		inode_release(cut[n]);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	CHECK(have_directory("d") && have_directory("d2") && have_directory("e"));
}

/*
 * On a volume that writes through, a free block whose sector went bad is not
 * taken: the next one is, for a file and for a directory, and the volume goes
 * on.  The block stays free for a later mount.
 */
static void
scenario_through_free_bad(void)
{
	struct inode *a;
	struct inode *b;
	uint64_t sa;
	uint64_t free_blocks;

	volume_mount(MOUNT_NO_JOURNAL | MOUNT_WRITE_THROUGH);
	a = small_file("a", 3000, 7);
	ANSWER(mount_sync_all(), 0);
	sa = find_value(7);
	ANSWER(a->i_op->truncate(a, 0), 0);
	ANSWER(mount_sync_all(), 0);
	free_blocks = volume_free_blocks();

	/* The block the next change would take goes bad. */
	bad(sa + 1, 1);
	b = small_file("b", 3000, 9);
	make_directory(volume->m_root, "d", NULL);
	make_directory(volume->m_root, "e", NULL);
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 0);
	CHECK(find_value(9) != sa);
	CHECK(volume_free_blocks() == free_blocks - 3);
	inode_release(a);
	inode_release(b);
	ANSWER(unmount("/vol", 0), 0);

	/* The changes are on the disk.  The next mount makes a journal, which is to meet no bad sector here. */
	bad(sa + 1, 0);
	volume_mount(0);
	CHECK(have_directory("d") && have_directory("e"));
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * When more new blocks in a row cannot be written than one change tries, the
 * change fails with EIO and takes no block, and nothing it left behind stops
 * the volume: the next change tries the blocks after those.
 */
static void
scenario_through_free_bad_all(void)
{
	struct inode *a;
	struct inode *b;
	uint64_t sa;
	uint64_t block;
	uint64_t free_blocks;
	unsigned n;

	volume_mount(MOUNT_NO_JOURNAL | MOUNT_WRITE_THROUGH);
	block = volume_block_sectors();
	a = small_file("a", 3000, 7);
	b = small_file("b", 0, 0);
	ANSWER(mount_sync_all(), 0);
	sa = find_value(7);
	ANSWER(a->i_op->truncate(a, 0), 0);
	ANSWER(mount_sync_all(), 0);
	free_blocks = volume_free_blocks();

	/* The next six blocks are bad: one change tries four of them. */
	for (n = 0; n < 6; n++)
		bad(sa + n * block + 1, 1);
	ANSWER(small_write(b, 3000, 9), EIO);
	CHECK(volume_free_blocks() == free_blocks);
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 0);

	/* The next change goes past them. */
	make_directory(volume->m_root, "d", NULL);
	ANSWER(small_write(b, 3000, 9), 0);
	ANSWER(mount_sync_all(), 0);
	CHECK(volume_free_blocks() == free_blocks - 2);
	CHECK(stops_said == 0);
	inode_release(a);
	inode_release(b);
	ANSWER(unmount("/vol", 0), 0);
	for (n = 0; n < 6; n++)
		bad(sa + n * block + 1, 0);
	volume_mount(0);
	CHECK(have_directory("d"));
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * A mount that cannot make the journal, for one bad sector a number of
 * sectors past the first free block, goes on without it: the changes, the
 * syncs and the unmount succeed, each time it is mounted, and the journal is
 * made once the sector is good.
 */
static void
journal_refused(
	uint64_t offset)
{
	static const char *const directories[] = { "d", "e" };
	static const char *const files[] = { "b", "c" };
	struct inode *a;
	uint64_t sa;
	unsigned n;

	/* Finds the block the journal's file takes first, and leaves it free. */
	volume_mount(MOUNT_NO_JOURNAL | MOUNT_WRITE_THROUGH);
	a = small_file("a", 3000, 7);
	ANSWER(mount_sync_all(), 0);
	sa = find_value(7);
	ANSWER(a->i_op->truncate(a, 0), 0);
	inode_release(a);
	ANSWER(unmount("/vol", 0), 0);
	bad(sa + offset, 1);

	/* Two mounts in a row go on without the journal, writing through. */
	for (n = 0; n < 2; n++) {
		volume_mount(0);
		CHECK((volume_disk->d_flags & DISK_WRITE_CACHED) == 0);
		make_directory(volume->m_root, directories[n], NULL);
		a = small_file(files[n], 3000, (uint8_t)(9 + n));
		ANSWER(mount_sync_all(), 0);
		inode_release(a);
		ANSWER(unmount("/vol", 0), 0);
		CHECK(stops_said == 0);
	}

	/* The journal is made on the good disk, and the changes are there. */
	bad(sa + offset, 0);
	volume_mount(0);
	CHECK((volume_disk->d_flags & DISK_WRITE_CACHED) != 0);
	CHECK(have_directory("d") && have_directory("e"));
	(void)find_value(9);
	(void)find_value(10);
	ANSWER(unmount("/vol", 0), 0);
}

/* The header is the first block. */
static void
scenario_journal_header_bad(void)
{
	journal_refused(1);
}

/*
 * The first commit record is the last sector of the first slot: 4088 sectors
 * after the header's 16, past the file's one indirect block.
 */
static void
scenario_journal_record_bad(void)
{
	journal_refused(16 + 4088 - 1 + 16);
}

/* The indirect block follows the twelve blocks an inode names itself. */
static void
scenario_journal_indirect_bad(void)
{
	journal_refused(12 * 16 + 1);
}

/*
 * A journal the disk takes when it is made, whose slots it later refuses a
 * write of: the commit stops the volume once; the next mounts find the
 * journal refused, make it again, check it and go on writing through, and the
 * journal is made once the sectors are good.  The offsets count sectors past
 * the first free block.
 */
static void
journal_commit_refused(
	const uint64_t *offsets,
	unsigned count)
{
	static const char *const directories[] = { "d", "e" };
	struct inode *a;
	uint64_t sa;
	unsigned n;

	/* Finds the block the journal's file takes first, and leaves it free. */
	volume_mount(MOUNT_NO_JOURNAL | MOUNT_WRITE_THROUGH);
	a = small_file("a", 3000, 7);
	ANSWER(mount_sync_all(), 0);
	sa = find_value(7);
	ANSWER(a->i_op->truncate(a, 0), 0);
	inode_release(a);
	ANSWER(unmount("/vol", 0), 0);

	/* Makes the journal on the good disk and commits one change through it. */
	volume_mount(0);
	CHECK((volume_disk->d_flags & DISK_WRITE_CACHED) != 0);
	make_directory(volume->m_root, "keep", NULL);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);

	/* The sectors go bad under the journal, and the next commit stops the volume. */
	for (n = 0; n < count; n++)
		bad(sa + offsets[n], 1);
	volume_mount(0);
	make_directory(volume->m_root, "lost", NULL);
	ANSWER(mount_sync_all(), EIO);
	CHECK(stops_said == 1);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);

	/* Two mounts in a row go on without the journal, writing through. */
	for (n = 0; n < 2; n++) {
		volume_mount(0);
		CHECK((volume_disk->d_flags & DISK_WRITE_CACHED) == 0);
		make_directory(volume->m_root, directories[n], NULL);
		ANSWER(mount_sync_all(), 0);
		ANSWER(unmount("/vol", 0), 0);
		CHECK(stops_said == 1);
	}

	/* The journal is made on the good disk, with what was committed and not what was lost. */
	for (n = 0; n < count; n++)
		bad(sa + offsets[n], 0);
	volume_mount(0);
	CHECK((volume_disk->d_flags & DISK_WRITE_CACHED) != 0);
	CHECK(have_directory("keep") && have_directory("d") && have_directory("e"));
	CHECK(!have_directory("lost"));
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * The third sector of each slot's payload: past the header's 16 and the
 * file's one indirect block, and in the second slot past the first's 4088.
 */
static void
scenario_journal_payload_bad(void)
{
	static const uint64_t offsets[] = { 16 + 16 + 2, 16 + 16 + 4088 + 2 };

	journal_commit_refused(offsets, 2);
}

/* The commit record of each slot, the last sector of it. */
static void
scenario_journal_record_late_bad(void)
{
	static const uint64_t offsets[] = { 16 + 16 + 4088 - 1, 16 + 16 + 2 * 4088 - 1 };

	journal_commit_refused(offsets, 2);
}

/* Counts the bytes the disk was asked to write. */
static void
count_written(
	const struct bio *bio,
	int error)
{
	(void)error;
	if (bio->b_op == BIO_WRITE)
		written_bytes += (uint64_t)bio->b_block_count * disk_sector_size;
}

/*
 * A new volume's first mount, and the mount after it, do not write every
 * block of the journal (4 MiB on this volume) to check it.
 */
static void
scenario_journal_make_plain(void)
{
	unsigned n;

	each_request = count_written;
	for (n = 0; n < 2; n++) {
		written_bytes = 0;
		volume_mount(0);
		CHECK((volume_disk->d_flags & DISK_WRITE_CACHED) != 0);
		ANSWER(unmount("/vol", 0), 0);
		CHECK(written_bytes < UINT64_C(4) * 1024 * 1024);
	}
	each_request = NULL;
}

/*
 * On a volume that writes through, slow bad content cuts a barrier short:
 * the change that needs it fails instead of counting on what was not
 * written.
 */
static void
scenario_through_slow(void)
{
	struct inode *a;
	struct inode *b;
	struct inode *c;
	uint64_t sa;
	uint64_t sb;

	volume_mount(MOUNT_NO_JOURNAL | MOUNT_WRITE_THROUGH);
	a = small_file("a", 3000, 1);
	b = small_file("b", 3000, 3);
	c = small_file("c", 3000, 5);
	ANSWER(mount_sync_all(), 0);
	sa = find_value(1);
	bad(sa + 1, 1);
	ANSWER(small_write(a, 3000, 2), EIO);
	sb = find_value(3);
	bad(sb + 1, 1);
	ANSWER(small_write(b, 3000, 4), EIO);

	/*
	 * Each failing request takes longer than a sync's time for failures, so
	 * a barrier ends with the second line not tried.  Cutting a file frees
	 * its block only once the new inode is on the disk: the new size is
	 * recorded, so the cut answers success, and the failure is the next
	 * sync's to report.
	 */
	fail_cost = 12000;
	ANSWER(c->i_op->truncate(c, 0), 0);
	ANSWER(mount_sync_all(), EIO);
	inode_release(a);
	inode_release(b);
	inode_release(c);
}

/*
 * Bad content beside directory blocks does not stop the volume: the journal
 * writes the directories home by itself, and the content is given up.
 */
static void
edge_home(void)
{
	struct inode *file[24];
	struct inode *directory[24];
	uint64_t sector;
	char name[3];
	unsigned n;

	volume_mount(0);
	name[2] = 0;
	for (n = 0; n < 24; n++) {
		name[0] = 'f';
		name[1] = (char)('a' + n);
		file[n] = small_file(name, 3000, (uint8_t)(100 + n));
		name[0] = 'd';
		make_directory(volume->m_root, name, &directory[n]);
	}
	ANSWER(mount_sync_all(), 0);
	for (n = 0; n < 24; n++) {
		sector = find_value((uint8_t)(100 + n));
		bad(sector, 1);
		ANSWER(small_write(file[n], 3000, 2), 0);
	}
	for (n = 0; n < 24; n++)
		make_directory(directory[n], "sub", NULL);
	for (n = 0; n < 4; n++) {
		pass_time(5000);
		(void)mount_sync_all();
	}
	make_directory(directory[0], "after", NULL);
	for (n = 0; n < 4; n++) {
		if (mount_sync_all() == 0)
			break;
		pass_time(5000);
	}
	ANSWER(mount_sync_all(), 0);
}

/* A volume that starts inside a line of its disk. */
static void
scenario_edge_home(void)
{
	edge_home();
}

/* The same on a volume that starts on a line. */
static void
scenario_edge_home_aligned(void)
{
	edge_home();
}

/*
 * Content given up is told to the file that wrote it, not to a later one
 * with the same inode number: the block here is one nobody has, under a
 * number of the file "a" with a generation that is not its own.
 */
static void
scenario_lost_other(void)
{
	static uint8_t data[TEST_SECTOR];
	struct io_context context;
	struct inode *a;
	uint64_t sector;
	unsigned n;

	volume_mount(0);
	a = small_file("a", 3000, 1);
	ANSWER(mount_sync_all(), 0);

	/* A sector near the end of the volume, which no file has. */
	sector = image_bytes / TEST_SECTOR - 64;
	kern_memset(data, 0x33, sizeof(data));
	kern_memset(&context, 0, sizeof(context));
	context.content_owner = UINT64_C(0xdeadbeef00000000) | (uint32_t)a->i_ino;
	ANSWER(disk_write_context(volume_disk, sector, 1, data, &context), 0);
	bad(sector, 1);
	for (n = 0; n < 3; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}
	ANSWER(mount_sync_all(), 0);
	ANSWER(fsync_inode(a), 0);

	/* Content whose file the cache could not keep track of. */
	bad(sector, 0);
	ANSWER(disk_write_context(volume_disk, sector + 16, 1, data, &context), 0);
	context.content_owner = IO_CONTENT_UNKNOWN;
	ANSWER(disk_write_context(volume_disk, sector + 32, 1, data, &context), 0);
	bad(sector + 32, 1);
	for (n = 0; n < 3; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}
	ANSWER(mount_sync_all(), 0);
	ANSWER(fsync_inode(a), 0);
	inode_release(a);
}

/* The volume's sector where a file's first bytes are. */
static uint64_t
block_sector(
	struct inode *inode,
	unsigned bytes)
{
	struct inode_data_extent extent;

	CHECK(inode->i_op->data_map(inode, 0, bytes, INODE_DATA_READ, NULL, &extent) == 0);
	CHECK(extent.kind == INODE_DATA_MAPPED);
	return extent.sector;
}

/*
 * On a volume with a claimed file elsewhere, as a swap file in use is, a
 * commit writes zeroes over the blocks another file was given and never
 * wrote.
 */
static void
scenario_claim_commit(void)
{
	struct inode_data_extent extent;
	struct inode *a;
	unsigned n;

	volume_mount(0);
	a = small_file("a", 8192, 0x61);
	ANSWER(mount_sync_all(), 0);
	volume_claimed = 1;

	/* The blocks hold a former owner's bytes when the file is given them. */
	ANSWER(a->i_op->data_map(a, 8192, 16384, INODE_DATA_ALLOCATE, NULL, &extent), 0);
	CHECK(extent.kind == INODE_DATA_NEW && extent.length == 16384);
	kern_memset(image + extent.sector * TEST_SECTOR, 0xee, 16384);

	/* The commit writes the zeroes, and the volume goes on. */
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 0);
	for (n = 0; n < 16384 / TEST_SECTOR; n++)
		CHECK(image_byte(extent.sector + n) == 0);
	make_directory(volume->m_root, "d", NULL);
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 0);
	inode_release(a);
}

/*
 * On a volume with a claimed file elsewhere, a truncation clears the rest of
 * the block the new end is in.
 */
static void
scenario_claim_truncate(void)
{
	uint64_t sector;
	struct inode *a;

	volume_mount(0);
	a = small_file("a", 8192, 0x61);
	ANSWER(mount_sync_all(), 0);
	sector = block_sector(a, 8192);
	volume_claimed = 1;

	/* The bytes past the new end go, and those before it stay. */
	ANSWER(vm_resize_truncate(a, 5000), 0);
	ANSWER(mount_sync_all(), 0);
	CHECK(image[sector * TEST_SECTOR + 4999] == 0x61);
	CHECK(image[sector * TEST_SECTOR + 5000] == 0);
	CHECK(image[sector * TEST_SECTOR + 8191] == 0);
	CHECK(stops_said == 0);
	inode_release(a);
}

/* The read side of the page cache's own requests, which no scenario uses. */
void
vm_object_page_isync_drop(
	struct vm_object_page *page)
{
	(void)page;
}

/* The way through the file's own write, which a run with its blocks does not take. */
static ssize_t
no_fallback(
	void *argument,
	off_t offset,
	const void *data,
	size_t length)
{
	(void)argument;
	(void)offset;
	(void)data;
	(void)length;
	return -EIO;
}

/*
 * On a volume with a claimed file elsewhere, the page cache writes a page to
 * the blocks the file was just given.  The commit after it writes zeroes over
 * the blocks no page was written to, and leaves the page's bytes.
 */
static void
claim_cache(
	int vector)
{
	static uint8_t memory[KERN_PAGE_SIZE] __attribute__((aligned(KERN_PAGE_SIZE)));
	static struct vm_object_page page;
	struct vm_object_page *pages[1];
	struct inode_data_extent extent;
	struct inode *a;
	unsigned n;

	if (vector)
		volume_disk->d_flags |= DISK_PAGE_VECTOR;
	volume_mount(0);
	a = small_file("a", 8192, 0x61);
	ANSWER(mount_sync_all(), 0);
	volume_claimed = 1;

	/* The blocks hold a former owner's bytes when the file is given them. */
	ANSWER(a->i_op->data_map(a, 8192, 16384, INODE_DATA_ALLOCATE, NULL, &extent), 0);
	CHECK(extent.kind == INODE_DATA_NEW && extent.length == 16384);
	kern_memset(image + extent.sector * TEST_SECTOR, 0xee, 16384);

	/* The page's bytes are on the disk once it is written. */
	page.pmem.paddr = (uintptr_t)memory;
	kern_memset(memory, 0x77, sizeof(memory));
	pages[0] = &page;
	page_list_writes = 0;
	ANSWER(vm_object_io_write_pages(a, 8192, pages, 1, sizeof(memory), NULL, no_fallback, NULL), 0);
	if (vector)
		CHECK(page_list_writes != 0);
	else
		CHECK(page_list_writes == 0);
	for (n = 0; n < sizeof(memory) / TEST_SECTOR; n++)
		CHECK(image_byte(extent.sector + n) == 0x77);

	/* The commit keeps them, and zeroes what follows. */
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 0);
	for (n = 0; n < sizeof(memory) / TEST_SECTOR; n++)
		CHECK(image_byte(extent.sector + n) == 0x77);
	CHECK(image_byte(extent.sector + 8192 / TEST_SECTOR) == 0);
	inode_release(a);
}

/* The page cache's write on a disk that takes one buffer a request. */
static void
scenario_claim_cache(void)
{
	claim_cache(0);
}

/* The same on a disk that takes page lists. */
static void
scenario_claim_cache_vector(void)
{
	claim_cache(1);
}

/* Fails three syncs of the volume over a bad sector of content, the third giving it up. */
static void
lose_content(void)
{
	unsigned n;

	for (n = 0; n < 3; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}
	ANSWER(mount_sync_all(), 0);
}

/*
 * A volume with no journal gives up content of each way a file's bytes are
 * written: a block allocated for them and a whole block written over.  Each
 * time the file is told, and no other one.
 */
static void
scenario_every_write(void)
{
	struct inode *a;
	struct inode *b;
	struct inode *d;

	volume_mount(MOUNT_NO_JOURNAL);
	d = small_file("d", 3000, 1);
	ANSWER(mount_sync_all(), 0);

	/* A new block, not yet on the disk, goes bad. */
	a = small_file("a", 8192, 2);
	bad(block_sector(a, 8192), 1);
	lose_content();
	ANSWER(fsync_inode(a), EIO);
	ANSWER(fsync_inode(d), 0);

	/* A block written over goes bad. */
	b = small_file("b", 8192, 3);
	ANSWER(mount_sync_all(), 0);
	bad(block_sector(b, 8192), 1);
	ANSWER(small_write(b, 8192, 4), 0);
	lose_content();
	ANSWER(fsync_inode(b), EIO);
	ANSWER(fsync_inode(d), 0);

	inode_release(b);
	inode_release(a);
	inode_release(d);
}

/*
 * The block a truncation clears the end of goes bad.  On a volume off the
 * lines the truncation writes it through the buffer cache, as the file's
 * content, from the page the new end falls in to the block's end.
 */
static void
scenario_tail_clear(void)
{
	struct inode *c;
	struct inode *d;

	volume_mount(MOUNT_NO_JOURNAL);
	d = small_file("d", 3000, 1);
	c = small_file("c", 8192, 5);
	ANSWER(mount_sync_all(), 0);
	bad(find_value(5) + 4096U / TEST_SECTOR, 1);
	ANSWER(vm_resize_truncate(c, 5000), 0);
	lose_content();
	ANSWER(fsync_inode(c), EIO);
	ANSWER(fsync_inode(d), 0);
	inode_release(c);
	inode_release(d);
}

/* The first sector of the image that begins with a record's magic. */
static uint64_t
find_magic(
	const char *magic)
{
	uint64_t sector;

	for (sector = 0; sector < image_bytes / TEST_SECTOR; sector++) {
		if (kern_memcmp(image + sector * TEST_SECTOR, magic, 4) == 0)
			return sector;
	}
	CHECK(!"the magic is on the disk");
	return 0;
}

/*
 * A bad sector of the tail journal's records stops the volume.  The records
 * are no file's content, though a file's write made them: no later sync gives
 * them up as the file's.
 */
static void
scenario_tail_log(void)
{
	struct inode *a;
	uint64_t journal;
	unsigned n;

	journal = find_magic("ZUJ2");
	volume_mount(0);
	a = small_file("a", 3000, 1);
	ANSWER(mount_sync_all(), 0);
	bad(journal + 3, 1);
	ANSWER(small_write(a, 3000, 2), EIO);

	/* The stop is told once, and nothing is left to give up. */
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	for (n = 0; n < 5; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), 0);
	}
	inode_release(a);
}

/*
 * A bad sector of a snapshot's records is the volume's, not the file's whose
 * write was being copied: every sync fails while it cannot be written, until
 * the third try stops the volume.  A stopped volume's syncs succeed.
 */
static void
scenario_snapshot_record(void)
{
	struct snapshot_control request;
	struct inode *a;
	uint64_t record;
	unsigned n;

	record = find_magic("ZSL1");
	volume_mount(0);
	a = small_file("a", 3000, 1);
	ANSWER(mount_sync_all(), 0);
	kern_memset(&request, 0, sizeof(request));
	request.size = sizeof(request);
	request.version = KERN_SNAPSHOT_VERSION;
	request.command = KERN_SNAPSHOT_CREATE;
	ANSWER(volume->m_type->snapshotctl(volume, &request), 0);
	bad(record + 3, 1);
	ANSWER(small_write(a, 3000, 2), EIO);
	for (n = 0; n < 3; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}
	CHECK(stops_said == 1);
	for (n = 0; n < 3; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), 0);
	}
	inode_release(a);
}

/*
 * On a volume without the batched journal a file's fsync syncs the volume.
 * Another file's content that cannot be written fails that file's fsync and
 * the volume's sync, not this one's.
 */
static void
scenario_fsync_other(void)
{
	struct inode *a;
	struct inode *d;
	unsigned n;

	volume_mount(MOUNT_NO_JOURNAL);
	a = small_file("a", 8192, 1);
	d = small_file("d", 8192, 2);
	ANSWER(mount_sync_all(), 0);
	bad(block_sector(a, 8192), 1);
	ANSWER(small_write(a, 8192, 3), 0);

	/* The block still waits: its own file and the volume say so, the other file not. */
	pass_time(5000);
	ANSWER(fsync_inode(d), 0);
	ANSWER(fsync_inode(a), EIO);
	ANSWER(mount_sync_all(), EIO);

	/* The other file's syncs count the failures, and give the block up. */
	for (n = 0; n < 2; n++) {
		pass_time(5000);
		ANSWER(fsync_inode(d), 0);
	}
	ANSWER(fsync_inode(a), EIO);

	/* No sync of the volume saw the loss, so the next one says so. */
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	inode_release(d);
	inode_release(a);
}

/* Makes a directory in the root and answers what it did. */
static int
refused_directory(
	const char *name)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *directory;
	int error;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_DIR, 0755, 0, 0, 0, &request) == 0);
	error = inode_mkdir(volume->m_root, &component, &request, &directory);
	if (error == 0)
		inode_release(directory);
	return error;
}

/*
 * Syncs against a volume whose metadata or flush keeps failing.  The second
 * sync comes at once, so it counts as the first one again; the fourth, the
 * third counted, stops the volume.
 */
static void
failing_syncs(void)
{
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), EIO);
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	CHECK(stops_said == 0);
	make_directory(volume->m_root, "before", NULL);
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	CHECK(stops_said == 1);
}

/* A stopped volume takes no change, its next syncs succeed, and it can be unmounted and shut down. */
static void
stopped_ends(void)
{
	ANSWER(refused_directory("after"), EROFS);
	pass_time(5000);
	ANSWER(mount_sync_all(), 0);
	pass_time(5000);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
	ANSWER(system_shutdown_prepare(), 0);
	CHECK(stops_said == 1);
}

/* A volume without a journal whose writes all fail. */
static void
scenario_stop_metadata(void)
{
	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	make_directory(volume->m_root, "a", NULL);
	write_error = EIO;
	failing_syncs();
	stopped_ends();
}

/* A volume without a journal whose flush fails; its writes land. */
static void
scenario_stop_flush(void)
{
	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	make_directory(volume->m_root, "a", NULL);
	flush_error = EIO;
	failing_syncs();
	stopped_ends();
}

/*
 * A barrier counts as a sync does: after two failed syncs, the third failure
 * is met by the barrier of a truncation, and stops the volume for it rather
 * than for the rollback that follows.
 */
static void
scenario_stop_barrier(void)
{
	struct inode *a;
	unsigned n;

	volume_mount(MOUNT_NO_JOURNAL | MOUNT_WRITE_THROUGH);
	a = small_file("a", 3000, 1);
	ANSWER(mount_sync_all(), 0);
	flush_error = EIO;
	for (n = 0; n < 2; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}
	CHECK(stops_said == 0);
	pass_time(5000);
	ANSWER(a->i_op->truncate(a, 0), 0);
	CHECK(stops_said == 1);
	CHECK(kern_strcmp(stop_reason_said, "the same write kept failing") == 0);
	ANSWER(refused_directory("after"), EROFS);
	inode_release(a);
}

/* A flush that fails with an errno that says nothing of the bytes never stops the volume. */
static void
scenario_stop_transient(void)
{
	static const int errnos[2] = { EBUSY, ENOMEM };
	unsigned each;
	unsigned n;

	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	for (each = 0; each < 2; each++) {
		make_directory(volume->m_root, each == 0 ? "a" : "b", NULL);
		flush_error = errnos[each];
		for (n = 0; n < 4; n++) {
			pass_time(5000);
			ANSWER(mount_sync_all(), errnos[each]);
		}
		CHECK(stops_said == 0);
		flush_error = 0;
		pass_time(5000);
		ANSWER(mount_sync_all(), 0);
	}
	make_directory(volume->m_root, "later", NULL);
}

/* Two failures, a success and two more failures are not three in a row; the third after the success is. */
static void
scenario_stop_recovered(void)
{
	unsigned n;

	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	make_directory(volume->m_root, "a", NULL);
	ANSWER(mount_sync_all(), 0);
	flush_error = EIO;
	for (n = 0; n < 2; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}
	flush_error = 0;
	pass_time(5000);
	ANSWER(mount_sync_all(), 0);
	flush_error = EIO;
	for (n = 0; n < 2; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}
	CHECK(stops_said == 0);
	make_directory(volume->m_root, "b", NULL);
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	CHECK(stops_said == 1);
}

/* The file system's stop, which the shutdown uses, refuses the later writes and says why once. */
static void
scenario_stop_call(void)
{
	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	CHECK(volume->m_type->stop != NULL);
	volume->m_type->stop(volume, "a test", EIO);
	volume->m_type->stop(volume, "a test", EIO);
	CHECK(stops_said == 1);
	ANSWER(refused_directory("after"), EROFS);
}

/* Lets the next write into the batched journal fail for want of memory, which fails its commit. */
static void
short_of_memory(
	uint64_t journal)
{
	nomem_from = journal;
	nomem_end = journal + 8192;
	nomem_left = 1;
}

/*
 * A commit that fails for want of memory is the sync's answer, though a later
 * step fails too.  The lines the journal does not hold are written all the
 * same, and the one that keeps failing is counted and stops the volume.
 */
static void
scenario_stop_nomem(void)
{
	uint64_t journal;
	uint64_t far;
	unsigned n;

	far = image_bytes / TEST_SECTOR - 64;
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	journal = find_magic("ZUJ3");
	make_directory(volume->m_root, "a", NULL);
	put_block(far, 0, 7);
	put_block(far + 16, 0, 7);
	bad(far + 16, 1);
	for (n = 0; n < 2; n++) {
		pass_time(5000);
		short_of_memory(journal);
		ANSWER(mount_sync_all(), ENOMEM);
	}
	CHECK(image_byte(far) == 7);
	CHECK(stops_said == 0);
	pass_time(5000);
	short_of_memory(journal);
	ANSWER(mount_sync_all(), ENOMEM);
	CHECK(stops_said == 1);
	CHECK(kern_strcmp(stop_reason_said, "the same write kept failing") == 0);
}

/* A write the disk refuses, beside a commit short of memory, stops the volume at once. */
static void
scenario_stop_refused(void)
{
	uint64_t far;

	far = image_bytes / TEST_SECTOR - 64;
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	short_of_memory(find_magic("ZUJ3"));
	make_directory(volume->m_root, "a", NULL);
	put_block(far, 0, 7);
	bad(far, 1);
	bad_errno = EROFS;
	ANSWER(mount_sync_all(), ENOMEM);
	CHECK(stops_said == 1);
	CHECK(kern_strcmp(stop_reason_said, "the disk refuses writes") == 0);
}

/*
 * A disk that takes six seconds to fail a write: a sync that begins as the
 * counted one ends is not another try, so syncs made one after another reach
 * the third try with the fifth of them.
 */
static void
scenario_stop_slow(void)
{
	unsigned n;

	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	put_block(TEST_LINE, 0, 7);
	write_error = EIO;
	fail_cost = kern_ms_to_ticks(6000);
	for (n = 0; n < 4; n++)
		ANSWER(mount_sync_all(), EIO);
	CHECK(stops_said == 0);
	ANSWER(mount_sync_all(), EIO);
	CHECK(stops_said == 1);
}

/*
 * A flush that times out for ever: the shutdown's 13th preparation, with the
 * tries 5 s apart, passes without the volume, which has been stopped.
 */
static void
scenario_line_shutdown_limit(void)
{
	unsigned tries;

	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	make_directory(volume->m_root, "a", NULL);
	flush_error = ETIMEDOUT;

	/* Plays init, one preparation after another. */
	for (tries = 1; tries < 40; tries++) {
		if (system_shutdown_prepare() == 0)
			break;
		pass_time(kern_ms_to_ticks(5000));
	}
	printf("%u preparations\n", tries);
	CHECK(tries == 13);
	CHECK(fsync_inode(volume->m_root) == EROFS);
}

/* Makes one request of 4 KiB of the free blocks, or a flush, and answers its result. */
static int
plain_request(
	enum bio_op op)
{
	static uint8_t data[8U * TEST_SECTOR];
	struct bio request;
	int error;

	kern_memset(&request, 0, sizeof(request));
	request.b_op = op;
	if (op != BIO_FLUSH) {
		request.b_block = TEST_LINE;
		request.b_block_count = 8;
		request.b_data = data;
	}
	error = bio_submit(volume_disk, &request);
	if (error != 0)
		return error;
	error = bio_wait(&request);
	return error;
}

/*
 * A request waited for reports to the shutdown's limit whether it succeeds or
 * not: a failure's time counts from where the last success was waited for.
 */
static void
scenario_line_shutdown_bio(void)
{
	struct bio good;
	struct bio bad;
	uint64_t before;

	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	shutdown_limit_volume(volume);

	/* A flush that fails after 10 s is the volume's time. */
	flush_error = ETIMEDOUT;
	kern_memset(&bad, 0, sizeof(bad));
	bad.b_op = BIO_FLUSH;
	ANSWER(bio_submit(volume_disk, &bad), 0);
	pass_time(10000);
	ANSWER(bio_wait(&bad), ETIMEDOUT);
	CHECK(shutdown_limit_file(volume, ETIMEDOUT, 0) == 1);
	CHECK(volume->m_shutdown.failing >= 10000 && volume->m_shutdown.failing < 10100);

	/* A success submitted with a failure and waited for first covers the time they shared. */
	before = volume->m_shutdown.failing;
	flush_error = 0;
	kern_memset(&good, 0, sizeof(good));
	good.b_op = BIO_FLUSH;
	ANSWER(bio_submit(volume_disk, &good), 0);
	flush_error = ETIMEDOUT;
	kern_memset(&bad, 0, sizeof(bad));
	bad.b_op = BIO_FLUSH;
	ANSWER(bio_submit(volume_disk, &bad), 0);
	pass_time(5000);
	ANSWER(bio_wait(&good), 0);
	ANSWER(bio_wait(&bad), ETIMEDOUT);
	CHECK(shutdown_limit_file(volume, ETIMEDOUT, 0) == 1);
	CHECK(volume->m_shutdown.failing - before < 100);

	/* What the screen says was written: not a read, a write that failed part way, or a flush. */
	flush_error = 0;
	ANSWER(plain_request(BIO_READ), 0);
	write_error = EIO;
	fail_bytes = 4096;
	ANSWER(plain_request(BIO_WRITE), EIO);
	write_error = 0;
	ANSWER(plain_request(BIO_FLUSH), 0);
	shutdown_limit_retry();
	CHECK(strstr(shutdown_said, "this try wrote 0 KiB") != NULL);
	ANSWER(plain_request(BIO_WRITE), 0);
	shutdown_limit_retry();
	CHECK(strstr(shutdown_said, "this try wrote 4 KiB") != NULL);
	shutdown_limit_end(0);
}

/* The block where line n of the lines spread four apart begins. */
static uint64_t
spread_line(
	unsigned n)
{
	return TEST_LINE + (uint64_t)n * 4U * TEST_LINE_BLOCKS;
}

/* Leaves lines of the cache dirty, each with one sector bad for so many times. */
static void
leave_bad_lines(
	unsigned count,
	uint64_t owner,
	int times)
{
	unsigned n;
	uint64_t at;

	for (n = 0; n < count; n++) {
		at = spread_line(n);
		put_block(at, owner, 7);
		bad(at, times);
	}
}

/*
 * Plays init: one preparation after another until one passes, 5 seconds apart
 * for 12, then a minute apart.  Answers how many there were.
 */
static unsigned
shutdown_until_done(void)
{
	unsigned tries;

	for (tries = 1; tries < 100; tries++) {
		if (system_shutdown_prepare() == 0)
			break;
		pass_time(kern_ms_to_ticks(tries <= 12 ? 5000 : 60000));
	}
	printf("%u preparations\n", tries);
	return tries;
}

/* Lines that each fail once, after 6 seconds: every one is written. */
static void
lines_pass_once(
	unsigned count,
	unsigned tries_expected)
{
	unsigned n;
	unsigned tries;

	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	leave_bad_lines(count, 0, 2);
	fail_cost = kern_ms_to_ticks(6000);

	tries = shutdown_until_done();
	CHECK(tries == tries_expected);
	for (n = 0; n < count; n++)
		CHECK(image_byte(spread_line(n)) == 7);
	CHECK(!volume->m_shutdown.gave_up && stops_said == 0);
}

static void
scenario_lines_once(void)
{
	lines_pass_once(20, 11);
}

static void
scenario_lines_once_many(void)
{
	lines_pass_once(60, 31);
}

/* Forty lines that fail for ever: the volume is given up. */
static void
lines_given_up(
	uint64_t owner,
	unsigned cost_ms,
	unsigned tries_expected,
	unsigned seconds)
{
	uint64_t began;
	uint64_t spent;
	unsigned tries;

	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	leave_bad_lines(40, owner, 1);
	bad_errno = owner == 0 ? ETIMEDOUT : EIO;
	fail_cost = kern_ms_to_ticks(cost_ms);

	began = ticks;
	tries = shutdown_until_done();
	spent = kern_ticks_to_ms(ticks - began);
	printf("%llu ms\n", (unsigned long long)spent);
	CHECK(tries == tries_expected);
	CHECK(spent / 1000U == seconds);
	CHECK(volume->m_shutdown.gave_up && stops_said == 1);
}

static void
scenario_lines_dead(void)
{
	lines_given_up(0, 6000, 6, 85);
}

static void
scenario_lines_dead_30(void)
{
	lines_given_up(0, 30000, 2, 125);
}

static void
scenario_lines_dead_90(void)
{
	lines_given_up(0, 90000, 1, 270);
}

static void
scenario_lines_dead_content(void)
{
	lines_given_up(99, 6000, 4, 93);
}

/*
 * Five lines of metadata, the first failing that many times, 10 s each, and
 * the shutdown's tries until one passes.
 */
static void
one_bad_line(
	int fails)
{
	unsigned n;

	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	for (n = 0; n < 5; n++)
		put_block(spread_line(n), 0, 7);
	bad(spread_line(0), fails + 1);
	bad_errno = ETIMEDOUT;
	fail_cost = kern_ms_to_ticks(10000);
	(void)shutdown_until_done();
	printf("flushes %u\n", flushes);
}

static void
scenario_line_rest_written(void)
{
	unsigned n;

	one_bad_line(6);
	for (n = 0; n < 5; n++)
		CHECK(image_byte(spread_line(n)) == 7);
	CHECK(flush_said[0] == '\0' && screen_reveals == 0);
}

static void
scenario_line_rest_lost(void)
{
	unsigned n;

	one_bad_line(9);
	CHECK(image_byte(spread_line(0)) != 7);
	for (n = 1; n < 5; n++)
		CHECK(image_byte(spread_line(n)) == 7);
	CHECK(strstr(flush_said, "could not be flushed (error 42); blocks of its cache not written: 1") != NULL);
	CHECK(flush_said_shown != 0);

	/* The medium is there, so no block is said to be lost with it. */
	CHECK(lost_lines_said == 0);
}

static void
scenario_line_rest_flush_dead(void)
{
	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	put_block(spread_line(0), 0, 7);
	flush_error = EIO;
	(void)shutdown_until_done();
	CHECK(strstr(flush_said, "could not be flushed (error 5)") != NULL);
	CHECK(strstr(flush_said, "blocks of its cache") == NULL);
	CHECK(flush_said_shown != 0);
}

/*
 * The same line as line-rest-written.  The volume never flushes here, so the
 * first flush of the shutdown is the one after the last tries.
 */
static void
scenario_line_rest_flush_last(void)
{
	unsigned n;

	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	for (n = 0; n < 5; n++)
		put_block(spread_line(n), 0, 7);
	bad(spread_line(0), 7);
	bad_errno = ETIMEDOUT;
	fail_cost = kern_ms_to_ticks(10000);
	flush_fails_number = flushes + 1U;
	(void)shutdown_until_done();
	printf("flushes %u, failed %u\n", flushes, flush_fails_number);
	for (n = 0; n < 5; n++)
		CHECK(image_byte(spread_line(n)) == 7);
	CHECK(strstr(flush_said, "could not be flushed (error 5)") != NULL);
	CHECK(strstr(flush_said, "blocks of its cache") == NULL);
}

/*
 * Two partitions of one disk, each with dirty lines: a partition's count has
 * its own lines alone, and the disk's has both.
 */
static void
scenario_lines_of_the_range(void)
{
	static uint8_t data[TEST_SECTOR];
	struct io_context context;
	struct disk *first;
	struct disk *second;
	unsigned n;

	first = partition("sda1", 1024, 1024);
	second = partition("sda2", 2048, 1024);
	kern_memset(data, 7, sizeof(data));
	kern_memset(&context, 0, sizeof(context));
	for (n = 0; n < 3; n++)
		CHECK(disk_write_context(first, (uint64_t)n * 4U * TEST_LINE_BLOCKS, 1, data, &context) == 0);
	for (n = 0; n < 5; n++)
		CHECK(disk_write_context(second, (uint64_t)n * 4U * TEST_LINE_BLOCKS, 1, data, &context) == 0);

	CHECK(buf_dirty_lines(first) == 3);
	CHECK(buf_dirty_lines(second) == 5);
	CHECK(buf_dirty_lines(volume_disk) == 8);
	ANSWER(buf_sync(volume_disk), 0);
	CHECK(buf_dirty_lines(volume_disk) == 0);
}

/* Forgets the mounts and mounts the volume again, as after a reboot. */
static void
remount_volume(void)
{
	struct mount *root;

	mount_reset();
	CHECK(filesystem_register(&root_type) == 0);
	CHECK(filesystem_register(&VOLUME_FILESYSTEM) == 0);
	CHECK(mount_root_create("stub", 0, NULL, &root) == 0);
	volume = NULL;
	volume_mount(0);
}

/*
 * A journal that goes without a commit takes its changes with it: nothing of
 * them reaches the volume afterwards, and the next mount has the last commit.
 */
static void
scenario_close_discards_ranges(void)
{
	static uint8_t before[64U * 1024U * 1024U];

	volume_mount(0);
	make_directory(volume->m_root, "a", NULL);
	ANSWER(mount_sync_all(), 0);
	CHECK(image_bytes <= sizeof(before));
	kern_memcpy(before, image, image_bytes);
	make_directory(volume->m_root, "b", NULL);

	/* The volume goes without the commit that an unmount makes first. */
	volume->m_type->unmount(volume);
	ANSWER(buf_sync(volume_disk), 0);
	CHECK(kern_memcmp(before, image, image_bytes) == 0);

	/* What was committed is all the next mount finds. */
	remount_volume();
	CHECK(have_directory("a"));
	CHECK(!have_directory("b"));
}

/* The bytes the cache holds dirty. */
static uint64_t
dirty_bytes(void)
{
	struct bufcache_stats stats;

	buf_get_stats(&stats);
	return stats.dirty_bytes;
}

/* The block where line n of the scenarios of the last writes begins. */
static uint64_t
left_line(
	unsigned n)
{
	return TEST_LINE + (uint64_t)n * TEST_LINE_BLOCKS;
}

/* Writes one block of each of count lines, as metadata with the value n + 1. */
static void
dirty_lines(
	uint64_t block,
	unsigned count)
{
	unsigned n;

	for (n = 0; n < count; n++)
		put_block(block + (uint64_t)n * TEST_LINE_BLOCKS, 0, (uint8_t)(n + 1));
}

/* Writes a whole line through the cache for an owner (0 for metadata). */
static void
dirty_whole(
	uint64_t block,
	uint64_t owner,
	uint8_t value)
{
	static uint8_t data[TEST_LINE_BLOCKS * TEST_SECTOR];
	struct io_context context;

	kern_memset(data, value, sizeof(data));
	kern_memset(&context, 0, sizeof(context));
	context.content_owner = owner;
	CHECK(disk_write_context(volume_disk, block, TEST_LINE_BLOCKS, data, &context) == 0);
}

/* Makes every block of a line bad or good. */
static void
bad_line(
	uint64_t block,
	int is)
{
	unsigned n;

	for (n = 0; n < TEST_LINE_BLOCKS; n++)
		bad(block + n, is);
}

/* Gives up what is left, after which the disk has nothing to write and can be emptied. */
static void
given_up(
	struct disk *disk,
	struct buf_left *left,
	uint64_t clean)
{
	unsigned count;

	ANSWER(buf_discard_dirty(disk, left), 0);
	CHECK(dirty_bytes() == clean);
	count = write_requests;
	pass_time(10000);
	flusher_pass();
	CHECK(write_requests == count);
	ANSWER(buf_invalidate_disk(disk, 0), 0);
}

/* Slow bad lines ahead of a good one do not keep it from the disk. */
static void
scenario_left_slow(void)
{
	struct buf_left left;
	uint64_t clean;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 31);
	for (n = 0; n < 30; n++)
		bad(left_line(n), 1);
	fail_cost = kern_ms_to_ticks(6000);

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(image_byte(left_line(30)) == 31);
	given_up(volume_disk, &left, clean);
	CHECK(left.metadata == 30U * TEST_SECTOR);
}

/* Lines that time out stop neither the ones behind them nor the count of what is given up. */
static void
scenario_left_timeout(void)
{
	struct buf_left left;
	uint64_t clean;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 100);
	for (n = 0; n < 6; n++)
		bad(left_line(n), 1);
	bad_errno = ETIMEDOUT;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	for (n = 6; n < 100; n++)
		CHECK(image_byte(left_line(n)) == n + 1);
	given_up(volume_disk, &left, clean);
	CHECK(left.metadata == 6U * TEST_SECTOR && left.content == 0 && left.journal == 0);
}

/* A line refused for want of memory is written when it is tried again. */
static void
scenario_left_nomem(void)
{
	struct buf_left left;
	uint64_t clean;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 3);
	nomem_from = left_line(1);
	nomem_end = left_line(2);
	nomem_left = 1;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(image_byte(left_line(1)) == 2);
	given_up(volume_disk, &left, clean);
	CHECK(left.metadata == 0);
}

/* A bad line leaves a run that failed whole to be written line by line. */
static void
scenario_left_pages(void)
{
	struct buf_left left;
	struct buf *buffer;
	uint64_t clean;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED | DISK_PAGE_VECTOR;
	clean = dirty_bytes();
	for (n = 0; n < 16; n++)
		dirty_whole(left_line(n), 0, (uint8_t)(n + 1));
	bad_line(left_line(7), 1);

	/* The first write takes the lines together, and marks every one of them as failed. */
	CHECK(buf_get(volume_disk, left_line(0), &buffer) == 0);
	CHECK(buf_writeback(buffer) != 0);
	buf_release(buffer);
	for (n = 0; n < 16; n++) {
		CHECK(buf_get(volume_disk, left_line(n), &buffer) == 0);
		CHECK((buffer->b_flags & BUF_ERROR) != 0);
		buf_release(buffer);
	}

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	for (n = 0; n < 16; n++) {
		if (n != 7)
			CHECK(image_byte(left_line(n)) == n + 1);
	}
	given_up(volume_disk, &left, clean);
	CHECK(left.metadata == TEST_LINE_BLOCKS * TEST_SECTOR);
}

/*
 * The failing writes end at their limit, with and without good writes between
 * them, and a line that failed is not tried twice.
 */
static void
scenario_left_limit(void)
{
	struct buf_left left;
	uint64_t clean;
	unsigned count;
	unsigned flushed;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 40);
	for (n = 0; n < 40; n++)
		bad(left_line(n), 1);
	fail_cost = kern_ms_to_ticks(6000);
	count = write_requests;
	flushed = flushes;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(write_requests - count == 10 && flushes == flushed);
	CHECK(left.ended == BUF_LEFT_TIME && left.failed == 10);
	CHECK(left.untried == 30U * TEST_SECTOR);
	given_up(volume_disk, &left, clean);
	CHECK(left.metadata == 40U * TEST_SECTOR);

	/* Five good lines, 6 s each, take nothing of the time for failures. */
	for (n = 0; n < 40; n++)
		bad(left_line(n), 0);
	dirty_lines(left_line(400), 45);
	for (n = 5; n < 45; n++)
		bad(left_line(400 + n), 1);
	write_cost = kern_ms_to_ticks(6000);
	count = write_requests;
	flushed = flushes;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(write_requests - count == 15 && flushes == flushed);
	CHECK(left.ended == BUF_LEFT_TIME && left.failed == 10);
	given_up(volume_disk, &left, clean);

	/* Lines that failed and left time over are written once each. */
	write_cost = 0;
	fail_cost = kern_ms_to_ticks(1000);
	dirty_lines(left_line(600), 3);
	for (n = 0; n < 3; n++)
		bad(left_line(600 + n), 1);
	count = write_requests;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(write_requests - count == 3 && left.ended == 0 && left.failed == 3);
	given_up(volume_disk, &left, clean);
}

/* One command that fails after a long time ends everything. */
static void
left_one_command(
	int errno_of_it,
	uint64_t cost,
	unsigned requests)
{
	struct buf_left left;
	uint64_t clean;
	uint64_t started;
	uint64_t spent;
	unsigned count;
	unsigned flushed;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	for (n = 0; n < 40; n++)
		dirty_whole(left_line(n), 0, (uint8_t)(n + 1));
	for (n = 0; n < 40; n++)
		bad_line(left_line(n), 1);
	bad_errno = errno_of_it;
	fail_cost = cost;
	count = write_requests;
	flushed = flushes;
	started = ticks;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	spent = ticks - started;
	printf("requests %u spent %llu\n", write_requests - count, (unsigned long long)spent);
	CHECK(write_requests - count == requests && flushes == flushed);
	CHECK(left.ended == BUF_LEFT_TIME);
	CHECK(spent >= cost * requests && spent < cost * requests + 100U);
	given_up(volume_disk, &left, clean);
}

static void
scenario_left_one_command(void)
{
	left_one_command(EIO, kern_ms_to_ticks(90000), 1);
}

static void
scenario_left_one_command_timeout(void)
{
	left_one_command(ETIMEDOUT, kern_ms_to_ticks(90000), 1);
}

/* A command of 40 s leaves room for one more, the first block of its run. */
static void
scenario_left_two_commands(void)
{
	left_one_command(EIO, kern_ms_to_ticks(40000), 2);
}

/* A disk that refuses writes gets one request. */
static void
scenario_left_refused(void)
{
	struct buf_left left;
	uint64_t clean;
	uint64_t started;
	unsigned count;
	unsigned flushed;
	unsigned reads;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 5);
	write_error = EROFS;
	count = write_requests;
	flushed = flushes;
	reads = read_requests;
	started = ticks;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(write_requests - count == 1 && flushes == flushed && read_requests == reads);
	CHECK(ticks - started < 100U);
	CHECK(left.ended == BUF_LEFT_GONE);
	given_up(volume_disk, &left, clean);
	CHECK(left.metadata == 5U * TEST_SECTOR);
}

/* The third write finds the medium gone, which the next writes wait for. */
static unsigned gone_writes;

static void
lose_medium_third(void)
{
	gone_writes++;
	if (gone_writes == 3) {
		write_error = ENXIO;
		return;
	}
	during_write = lose_medium_third;
}

static void
scenario_left_gone_during(void)
{
	struct buf_left left;
	unsigned count;
	unsigned flushed;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	dirty_lines(TEST_LINE, 10);
	during_write = lose_medium_third;
	count = write_requests;
	flushed = flushes;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(write_requests - count == 3 && flushes == flushed);
	CHECK(left.ended == BUF_LEFT_GONE && left.untried == 7U * TEST_SECTOR);
}

/* A disk that answers every request at once with EIO is asked for one block and given up. */
static void
scenario_left_dead_eio(void)
{
	struct buf_left left;
	uint64_t clean;
	uint64_t started;
	unsigned count;
	unsigned reads;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 300);
	write_error = EIO;
	read_error = EIO;
	count = write_requests;
	reads = read_requests;
	started = ticks;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(write_requests - count == 8 && read_requests - reads == 1);
	CHECK(ticks - started < 100U);
	CHECK(left.ended == BUF_LEFT_GONE && left.untried == 292U * TEST_SECTOR);
	given_up(volume_disk, &left, clean);
}

/* One bad block that fails at once is not the disk. */
static void
scenario_left_fast_bad(void)
{
	struct buf_left left;
	uint64_t clean;
	unsigned count;
	unsigned flushed;
	unsigned reads;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 100);
	bad(left_line(50), 1);
	count = write_requests;
	flushed = flushes;
	reads = read_requests;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	for (n = 0; n < 100; n++) {
		if (n != 50)
			CHECK(image_byte(left_line(n)) == n + 1);
	}
	CHECK(write_requests - count == 100);
	CHECK(read_requests == reads && flushes - flushed == 1 && left.ended == 0);
	given_up(volume_disk, &left, clean);
}

/* A long stretch of bad blocks asks the disk once, and the good lines behind it are written. */
static void
scenario_left_fast_bad_run(void)
{
	struct buf_left left;
	uint64_t clean;
	unsigned reads;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 320);
	for (n = 0; n < 300; n++)
		bad(left_line(n), 1);
	reads = read_requests;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(read_requests - reads == 1);
	for (n = 300; n < 320; n++)
		CHECK(image_byte(left_line(n)) == (uint8_t)(n + 1));
	given_up(volume_disk, &left, clean);
}

/* Bad lines around a good one: the line behind them all is written by the jumps. */
static void
scenario_left_leap(void)
{
	static const unsigned visited[4] = { 0, 2, 6, 14 };
	struct buf_left left;
	uint64_t clean;
	unsigned count;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 22);
	for (n = 0; n < 21; n++) {
		if (n != 11)
			bad(left_line(n), 1);
	}
	fail_cost = kern_ms_to_ticks(6000);
	count = write_requests;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(image_byte(left_line(21)) == 22);
	for (n = 0; n < 4; n++)
		CHECK(write_log[(count + n) % TEST_WRITE_LOG] == left_line(visited[n]));
	given_up(volume_disk, &left, clean);
}

/* The holder of a line, which fails its write after 90 s. */
static struct buf *held_line;

static void
fail_held_line(void)
{
	ticks += kern_ms_to_ticks(90000);
	held_line->b_flags |= BUF_ERROR;
	buf_release(held_line);
}

/* A line another writer holds and fails counts with the time for failures. */
static void
scenario_left_busy_failing(void)
{
	struct buf_left left;
	uint64_t clean;
	uint64_t started;
	uint64_t spent;
	unsigned count;
	unsigned flushed;
	unsigned form;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (form = 0; form < 2; form++) {
		clean = dirty_bytes();
		put_block(TEST_LINE, 0, 5);
		CHECK(buf_get(volume_disk, TEST_LINE, &held_line) == 0);
		if (form == 1)
			held_line->b_flags |= BUF_ERROR;
		during_wait = fail_held_line;
		count = write_requests;
		flushed = flushes;
		started = ticks;

		buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
		spent = ticks - started;
		CHECK(write_requests == count && flushes == flushed);
		CHECK(spent >= kern_ms_to_ticks(90000) && spent < kern_ms_to_ticks(90100));
		CHECK(left.ended == BUF_LEFT_TIME);
		given_up(volume_disk, &left, clean);
	}
}

/* The blocks a journal pinned are not written; the content beside them and other lines are. */
static void
scenario_left_pinned(void)
{
	static uint8_t data[TEST_SECTOR];
	struct buf_left left;
	unsigned count;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	kern_memset(data, 9, sizeof(data));
	CHECK(buf_write_pinned(volume_disk, 1600, 1, data, 7) == 0);
	put_block(808, 5, 3);
	CHECK(buf_write_pinned(volume_disk, 809, 1, data, 7) == 0);
	put_block(816, 0, 4);
	count = write_requests;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(image_byte(808) == 3 && image_byte(816) == 4);
	CHECK(image_byte(1600) != 9 && image_byte(809) != 9);
	for (n = count; n < write_requests; n++)
		CHECK(write_log[n % TEST_WRITE_LOG] != 1600 && write_log[n % TEST_WRITE_LOG] != 809);
}

/* A flush that fails after good writes is told, and nothing else. */
static void
scenario_left_flush_fails(void)
{
	struct buf_left left;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	dirty_lines(TEST_LINE, 3);
	flush_error = EIO;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(left.flush_error == EIO && left.failed == 0 && left.ended == 0);
}

/* What is given up is counted by what it was, and the disk's own copy is read again. */
static void
scenario_line_discard(void)
{
	static uint8_t data[TEST_SECTOR];
	struct buf_left left;
	uint64_t clean;
	uint8_t first;
	uint8_t second;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	first = image_byte(left_line(0));
	second = image_byte(left_line(2));
	dirty_whole(left_line(0), 0, 11);
	dirty_whole(left_line(1), 5, 12);
	put_block(left_line(2), 0, 13);
	write_error = EIO;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	given_up(volume_disk, &left, clean);
	CHECK(left.content == TEST_LINE_BLOCKS * TEST_SECTOR);
	CHECK(left.metadata == (TEST_LINE_BLOCKS + 1U) * TEST_SECTOR);
	CHECK(left.journal == 0);

	write_error = 0;
	CHECK(disk_read(volume_disk, left_line(0), 1, data) == 0 && data[0] == first);
	CHECK(disk_read(volume_disk, left_line(2), 1, data) == 0 && data[0] == second);
}

/* A pinned line is given up with the rest, and counted as the journal's. */
static void
scenario_line_discard_pinned(void)
{
	static uint8_t data[TEST_SECTOR];
	struct buf_left left;
	uint64_t clean;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	kern_memset(data, 9, sizeof(data));
	CHECK(buf_write_pinned(volume_disk, 1600, 1, data, 7) == 0);
	put_block(816, 0, 4);
	write_error = EIO;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	given_up(volume_disk, &left, clean);
	CHECK(left.journal == TEST_SECTOR && left.metadata == TEST_SECTOR);
	CHECK(image_byte(1600) != 9 && image_byte(816) != 4);
}

/* The two partitions of a line at 800: the own one begins at 804 (start) or ends there (end). */
static void
edge_disks(
	int start,
	struct disk **own,
	struct disk **other)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	if (start) {
		*own = partition("sda1", 804, 1000);
		*other = partition("sda2", 0, 804);
		return;
	}
	*own = partition("sda1", 0, 804);
	*other = partition("sda2", 804, 1000);
}

/* Reads one block of a disk and answers its first byte. */
static uint8_t
disk_byte(
	struct disk *disk,
	uint64_t block)
{
	static uint8_t data[TEST_SECTOR];

	CHECK(disk_read(disk, block, 1, data) == 0);
	return data[0];
}

/*
 * A partition that begins in a line gives up its own blocks alone: the other
 * one writes its block, and the counted failures of the line are its own.
 */
static void
scenario_line_discard_edge_start(void)
{
	struct buf_left left;
	struct disk *own;
	struct disk *other;
	uint64_t clean;
	uint8_t original;
	unsigned reads;
	unsigned n;

	edge_disks(1, &own, &other);
	clean = dirty_bytes();
	original = image_byte(805);
	put_on(own, 1, 0, 31);
	put_on(other, 801, 0, 32);
	bad(805, 1);
	for (n = 0; n < 2; n++)
		CHECK(sync_of(own) == EIO && learnt.used_up == 0);

	kern_memset(&left, 0, sizeof(left));
	ANSWER(buf_discard_dirty(own, &left), 0);
	CHECK(left.metadata == TEST_SECTOR);
	CHECK(image_byte(805) == original);
	bad(805, 0);

	bad(801, 1);
	CHECK(sync_of(other) == EIO && learnt.used_up == 0);
	bad(801, 0);
	CHECK(sync_of(other) == 0);
	CHECK(image_byte(801) == 32 && image_byte(805) == original);
	CHECK(dirty_bytes() == clean);
	reads = read_requests;
	CHECK(disk_byte(own, 1) == original);
	CHECK(read_requests == reads);
}

/* The same for a partition that ends in a line. */
static void
scenario_line_discard_edge_end(void)
{
	struct buf_left left;
	struct disk *own;
	struct disk *other;
	uint64_t clean;
	uint8_t original;

	edge_disks(0, &own, &other);
	clean = dirty_bytes();
	original = image_byte(801);
	put_on(own, 801, 0, 31);
	put_on(other, 1, 0, 32);

	kern_memset(&left, 0, sizeof(left));
	ANSWER(buf_discard_dirty(own, &left), 0);
	CHECK(sync_of(other) == 0);
	CHECK(image_byte(805) == 32 && image_byte(801) == original);
	CHECK(dirty_bytes() == clean);
	CHECK(disk_byte(own, 801) == original);
}

/* The other partition's pinned block stays pinned until its journal unpins it. */
static void
scenario_line_discard_edge_pinned(void)
{
	static uint8_t data[TEST_SECTOR];
	struct buf_left left;
	struct disk *own;
	struct disk *other;
	uint8_t original;
	uint8_t pinned_original;

	edge_disks(1, &own, &other);
	original = image_byte(805);
	pinned_original = image_byte(801);
	put_on(own, 1, 0, 31);
	kern_memset(data, 32, sizeof(data));
	CHECK(buf_write_pinned(other, 801, 1, data, 7) == 0);

	kern_memset(&left, 0, sizeof(left));
	ANSWER(buf_discard_dirty(own, &left), 0);
	CHECK(sync_of(other) == 0);
	CHECK(image_byte(801) == pinned_original);
	CHECK(buf_unpin(other, 801, 1, 7, NULL) == 0);
	CHECK(sync_of(other) == 0);
	CHECK(image_byte(801) == 32 && image_byte(805) == original);
}

/* A pin that only the given-up blocks held does not keep the other's block back. */
static void
scenario_line_discard_edge_stale_pin(void)
{
	static uint8_t data[TEST_SECTOR];
	struct buf_left left;
	struct disk *own;
	struct disk *other;
	uint64_t clean;
	uint8_t original;

	edge_disks(1, &own, &other);
	clean = dirty_bytes();
	original = image_byte(805);
	kern_memset(data, 31, sizeof(data));
	CHECK(buf_write_pinned(own, 1, 1, data, 7) == 0);
	put_on(other, 801, 0, 32);

	kern_memset(&left, 0, sizeof(left));
	ANSWER(buf_discard_dirty(own, &left), 0);
	CHECK(left.journal == TEST_SECTOR);
	CHECK(sync_of(other) == 0);
	CHECK(image_byte(801) == 32 && image_byte(805) == original);
	CHECK(dirty_bytes() == clean);
}

/* Nothing is read back after the writes, or the flush, failed. */
static void
scenario_line_discard_edge_gone(void)
{
	struct buf_left left;
	struct disk *own;
	struct disk *other;
	uint8_t original;
	unsigned reads;
	unsigned form;

	edge_disks(1, &own, &other);
	original = image_byte(805);
	for (form = 0; form < 4; form++) {
		put_on(own, 1, 0, 31);
		put_on(other, 801, 0, (uint8_t)(32 + form));
		kern_memset(&left, 0, sizeof(left));
		if (form == 0)
			left.ended = BUF_LEFT_TIME;
		if (form == 1)
			left.ended = BUF_LEFT_GONE;
		if (form == 2)
			left.failed = 1;
		if (form == 3)
			left.flush_error = EIO;
		reads = read_requests;

		ANSWER(buf_discard_dirty(own, &left), 0);
		CHECK(read_requests == reads);
		CHECK(sync_of(other) == 0);
		CHECK(image_byte(801) == 32 + form && image_byte(805) == original);
		CHECK(disk_byte(own, 1) == original);
	}
}

/*
 * A read that fails ends the reading, and the line reads the blocks that were
 * not read again only once it is clean.
 */
static void
scenario_line_discard_edge_bad_read(void)
{
	struct buf_left left;
	struct disk *own;
	struct disk *other;
	uint8_t first;
	uint8_t second;
	unsigned reads;
	unsigned form;

	edge_disks(1, &own, &other);
	first = image_byte(805);
	second = image_byte(807);
	for (form = 0; form < 2; form++) {
		put_on(own, 1, 0, 31);
		if (form == 0)
			put_on(own, 3, 0, 33);
		put_on(other, 801, 0, (uint8_t)(32 + form));
		kern_memset(&left, 0, sizeof(left));
		read_error = EIO;
		reads = read_requests;

		ANSWER(buf_discard_dirty(own, &left), 0);
		CHECK(read_requests - reads == 1);
		read_error = 0;
		CHECK(sync_of(other) == 0);
		CHECK(image_byte(801) == 32 + form);
		CHECK(image_byte(805) == first && image_byte(807) == second);
		CHECK(disk_byte(own, 1) == first && disk_byte(own, 3) == second);
	}
}

/* The one line held while the others are given up. */
static unsigned waits;
static uint64_t wait_clean;

static void
release_held_line(void)
{
	CHECK(dirty_bytes() - wait_clean == TEST_LINE_BLOCKS * TEST_SECTOR);
	waits++;
	buf_release(held_line);
}

/* A held line is waited for after the others are given up. */
static void
scenario_line_discard_busy(void)
{
	struct buf_left left;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	wait_clean = dirty_bytes();
	dirty_lines(TEST_LINE, 3);
	CHECK(buf_get(volume_disk, TEST_LINE, &held_line) == 0);
	during_wait = release_held_line;

	kern_memset(&left, 0, sizeof(left));
	ANSWER(buf_discard_dirty(volume_disk, &left), 0);
	CHECK(waits == 1);
	CHECK(dirty_bytes() == wait_clean);
}

/* The next volume on the disk begins with nothing counted against it. */
static void
scenario_line_discard_counts(void)
{
	struct buf_left left;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(TEST_LINE, 0, 1);
	volume_disk->d_flush_failures = 2;
	volume_disk->d_sync_suspect = TEST_LINE + 1U;
	volume_disk->d_sync_resume = TEST_LINE + TEST_LINE_BLOCKS;

	kern_memset(&left, 0, sizeof(left));
	ANSWER(buf_discard_dirty(volume_disk, &left), 0);
	CHECK(volume_disk->d_flush_failures == 0);
	CHECK(volume_disk->d_sync_suspect == 0 && volume_disk->d_sync_resume == 0);
}

/* The lines of a disk that takes no I/O are given up, and nothing is asked of it. */
static void
given_up_lost(
	struct disk *disk,
	struct buf_left *left,
	uint64_t dirty)
{
	unsigned writes;
	unsigned reads;

	writes = write_requests;
	reads = read_requests;
	ANSWER(buf_discard_dirty(disk, left), 0);
	CHECK(dirty_bytes() == dirty);
	CHECK(write_requests == writes && read_requests == reads);
}

/* Nothing that was given up is written afterwards. */
static void
nothing_later(void)
{
	unsigned writes;

	writes = write_requests;
	pass_time(10000);
	flusher_pass();
	CHECK(write_requests == writes);
}

/* A medium already gone takes no write, and what waits for it is counted and given up. */
static void
scenario_left_revoked(void)
{
	struct buf_left left;
	uint64_t clean;
	unsigned count;
	unsigned flushed;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 3);
	dirty_whole(left_line(5), 5, 9);
	disk_media_revoke(volume_disk);
	count = write_requests;
	flushed = flushes;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(write_requests == count && flushes == flushed);
	CHECK(left.ended == BUF_LEFT_GONE && left.failed == 0);
	CHECK(left.untried == (3U + TEST_LINE_BLOCKS) * TEST_SECTOR);
	given_up_lost(volume_disk, &left, clean);
	CHECK(left.metadata == 3U * TEST_SECTOR && left.content == TEST_LINE_BLOCKS * TEST_SECTOR);
	nothing_later();
	CHECK(buf_discard_media(volume_disk) == 0);
	CHECK(dirty_bytes() == clean);
}

/* The medium goes during the first write. */
static void
lose_medium_now(void)
{
	disk_media_revoke(volume_disk);
	write_error = EIO;
}

static void
scenario_left_revoked_during(void)
{
	struct buf_left left;
	uint64_t clean;
	unsigned count;
	unsigned flushed;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 10);
	during_write = lose_medium_now;
	count = write_requests;
	flushed = flushes;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(write_requests - count == 1 && flushes == flushed);
	CHECK(left.ended == BUF_LEFT_GONE && left.failed == 1);
	CHECK(left.untried == 9U * TEST_SECTOR);
	given_up_lost(volume_disk, &left, clean);
	CHECK(left.metadata == 10U * TEST_SECTOR);
	nothing_later();
	CHECK(buf_discard_media(volume_disk) == 0);
	CHECK(dirty_bytes() == clean);
}

/* The medium behind the disk is gone, as under a file on a lost disk. */
static void
scenario_left_revoked_backing(void)
{
	struct buf_left left;
	struct disk *backing;
	struct disk *own;
	struct disk *other;
	uint64_t clean;
	unsigned count;

	backing = disk_alloc();
	CHECK(backing != NULL);
	kern_strcpy(backing->d_name, "sdb");
	backing->d_block_size = TEST_SECTOR;
	backing->d_block_count = 1000;
	backing->d_max_transfer_blocks = 128;
	backing->d_ops = volume_disk->d_ops;
	CHECK(disk_create(backing) == 0);
	volume_disk->d_media_backing = backing;
	edge_disks(1, &own, &other);
	clean = dirty_bytes();
	put_on(own, 1, 0, 31);
	put_on(other, 801, 0, 32);
	disk_media_revoke(backing);
	count = write_requests;

	buf_write_left(own, BUF_LAST_WRITE_MS, &left);
	CHECK(write_requests == count && left.ended == BUF_LEFT_GONE);
	CHECK(left.untried == TEST_SECTOR);

	/* A record that tells of no failure still has nothing read. */
	kern_memset(&left, 0, sizeof(left));
	given_up_lost(own, &left, clean + TEST_LINE_BLOCKS * TEST_SECTOR);
	CHECK(left.ended == 0 && left.metadata == TEST_SECTOR);
	given_up_lost(other, &left, clean);
	CHECK(left.ended == 0);
	nothing_later();
	CHECK(buf_discard_media(volume_disk) == EINVAL);
	CHECK(dirty_bytes() == clean);
}

/* Lines a removed medium never took are counted once, in one line. */
static void
scenario_lost_lines_discard(void)
{
	uint64_t clean;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 3);
	disk_media_revoke(volume_disk);
	CHECK(buf_discard_media(volume_disk) == 0);
	CHECK(dirty_bytes() == clean);
	CHECK(lost_lines_said == 1);
	CHECK(kern_strcmp(lost_said, "disk: sda: the medium is gone; blocks of its cache lost: 3\n") == 0);

	/* Nothing is left to say a second time. */
	CHECK(buf_discard_media(volume_disk) == 0);
	CHECK(lost_lines_said == 1);
}

/* The lines of a partition are the lines of its disk, and are said of it. */
static void
scenario_lost_lines_partition(void)
{
	static uint8_t data[TEST_SECTOR];
	struct io_context context;
	struct disk *part;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	part = partition("sda1", 1024, 1024);
	kern_memset(data, 7, sizeof(data));
	kern_memset(&context, 0, sizeof(context));
	CHECK(disk_write_context(part, 0, 1, data, &context) == 0);
	disk_media_revoke(volume_disk);
	CHECK(buf_discard_media(volume_disk) == 0);
	CHECK(lost_lines_said == 1);
	CHECK(kern_strcmp(lost_said, "disk: sda: the medium is gone; blocks of its cache lost: 1\n") == 0);
}

/* Lines the medium took are not lost. */
static void
scenario_lost_lines_none(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	dirty_lines(TEST_LINE, 3);
	ANSWER(buf_sync(volume_disk), 0);
	disk_media_revoke(volume_disk);
	CHECK(buf_discard_media(volume_disk) == 0);
	CHECK(lost_lines_said == 0);
}

/* Lines no longer wanted, discarded while the medium is there, are not lost with it. */
static void
scenario_lost_lines_discarded(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	dirty_lines(TEST_LINE, 3);
	ANSWER(buf_invalidate(volume_disk, TEST_LINE, 3U * TEST_LINE_BLOCKS, BUF_INVALIDATE_DISCARD), 0);
	disk_media_revoke(volume_disk);
	CHECK(buf_discard_media(volume_disk) == 0);
	CHECK(lost_lines_said == 0);
}

/* The line lost-lines-held keeps busy while the cache is emptied. */
static struct buf *held_line;

static void
hold_line_now(void)
{
	held_line->b_busy = 1;
}

/* A call that could not take every line says nothing; the last one says them all. */
static void
scenario_lost_lines_held(void)
{
	uint64_t clean;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 3);
	ANSWER(buf_get(volume_disk, TEST_LINE + 2U * TEST_LINE_BLOCKS, &held_line), 0);
	buf_release(held_line);
	disk_media_revoke(volume_disk);
	during_release = hold_line_now;
	CHECK(buf_discard_media(volume_disk) == EBUSY);
	CHECK(lost_lines_said == 0);
	held_line->b_busy = 0;
	CHECK(buf_discard_media(volume_disk) == 0);
	CHECK(dirty_bytes() == clean);
	CHECK(lost_lines_said == 1);
	CHECK(kern_strcmp(lost_said, "disk: sda: the medium is gone; blocks of its cache lost: 3\n") == 0);
}

/* A shutdown meets a removed disk whose lines nothing has given up yet. */
static void
scenario_lost_lines_shutdown(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	dirty_lines(TEST_LINE, 3);
	disk_media_revoke(volume_disk);
	(void)shutdown_until_done();
	CHECK(lost_lines_said == 1);
	CHECK(kern_strcmp(lost_said, "shutdown: sda: the medium is gone; blocks of its cache lost: 3\n") == 0);
	CHECK(lost_said_shown != 0);
	CHECK(flush_said[0] == '\0');
}

/* A removed disk with nothing in the cache is left in silence. */
static void
scenario_lost_lines_shutdown_none(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	disk_media_revoke(volume_disk);
	(void)shutdown_until_done();
	CHECK(lost_lines_said == 0);
	CHECK(screen_reveals == 0 && flush_said[0] == '\0');
}

/*
 * Empties the cache of a removed disk as far as one held line allows: three
 * dirty lines are there, and the line at the given block is held busy.
 */
static void
stop_discard_at(
	uint64_t block)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	dirty_lines(TEST_LINE, 3);
	ANSWER(buf_get(volume_disk, block, &held_line), 0);
	buf_release(held_line);
	disk_media_revoke(volume_disk);
	during_release = hold_line_now;
	CHECK(buf_discard_media(volume_disk) == EBUSY);
	CHECK(lost_lines_said == 0);
}

/* What the shutdown of a removed disk has to say for three lines. */
static void
check_shutdown_said_three(void)
{
	CHECK(lost_lines_said == 1);
	CHECK(kern_strcmp(lost_said, "shutdown: sda: the medium is gone; blocks of its cache lost: 3\n") == 0);
	CHECK(lost_said_shown != 0);
}

/* The held line is a clean one, so every dirty line is already given up. */
static void
scenario_lost_lines_stopped_gone(void)
{
	stop_discard_at(TEST_LINE + 3U * TEST_LINE_BLOCKS);
	(void)shutdown_until_done();
	check_shutdown_said_three();
	held_line->b_busy = 0;
}

/* The held line is a dirty one: two are given up and one is left. */
static void
scenario_lost_lines_stopped_left(void)
{
	stop_discard_at(TEST_LINE + 2U * TEST_LINE_BLOCKS);
	(void)shutdown_until_done();
	check_shutdown_said_three();
	held_line->b_busy = 0;
}

/* The discard goes on after the shutdown has said the number. */
static void
scenario_lost_lines_said_once(void)
{
	stop_discard_at(TEST_LINE + 2U * TEST_LINE_BLOCKS);
	(void)shutdown_until_done();
	CHECK(lost_lines_said == 1);
	held_line->b_busy = 0;
	CHECK(buf_discard_media(volume_disk) == 0);
	CHECK(lost_lines_said == 1);
}

/* A shutdown that runs when the first line of three has been given up. */
static void
shut_down_now(void)
{
	(void)shutdown_until_done();
}

static void
scenario_lost_lines_during(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	dirty_lines(TEST_LINE, 3);
	disk_media_revoke(volume_disk);
	during_release = shut_down_now;
	CHECK(buf_discard_media(volume_disk) == 0);
	check_shutdown_said_three();
}

/* Nothing to say takes nothing; a number once taken is not given out again. */
static void
scenario_lost_lines_taken_once(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	disk_media_revoke(volume_disk);
	CHECK(buf_take_lost_lines(volume_disk) == 0);
	CHECK(volume_disk->d_lost_said == 0);
	volume_disk->d_lost_lines = 3;
	CHECK(buf_take_lost_lines(volume_disk) == 3);
	CHECK(buf_take_lost_lines(volume_disk) == 0);
}

/* The write under way as the medium goes is answered ESTALE, not ENXIO. */
static void
scenario_lost_lines_mid_write(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	dirty_lines(TEST_LINE, 10);
	during_write = lose_medium_now;
	(void)shutdown_until_done();
	CHECK(lost_lines_said == 1);
	CHECK(kern_strcmp(lost_said, "shutdown: sda: the medium is gone; blocks of its cache lost: 10\n") == 0);
	CHECK(lost_said_shown != 0);
}

/*
 * A partition that is no longer live takes no write and no read, and its
 * blocks are counted and given up; the neighbour in the line writes its own.
 */
static void
scenario_left_not_live(void)
{
	struct buf_left left;
	struct disk *own;
	struct disk *other;
	uint64_t clean;
	uint8_t original;
	unsigned state;
	unsigned count;

	edge_disks(1, &own, &other);
	clean = dirty_bytes();
	original = image_byte(805);
	put_on(own, 1, 0, 31);
	put_on(other, 801, 0, 32);

	/* Any state but the live one it has. */
	state = own->d_state;
	own->d_state = state + 1U;
	count = write_requests;

	buf_write_left(own, BUF_LAST_WRITE_MS, &left);
	CHECK(write_requests == count && left.ended == BUF_LEFT_GONE && left.failed == 0);
	CHECK(left.untried == TEST_SECTOR);
	kern_memset(&left, 0, sizeof(left));
	given_up_lost(own, &left, clean + TEST_LINE_BLOCKS * TEST_SECTOR);
	CHECK(left.ended == 0 && left.metadata == TEST_SECTOR);
	own->d_state = state;

	CHECK(sync_of(other) == 0);
	CHECK(image_byte(801) == 32 && image_byte(805) == original);
	CHECK(dirty_bytes() == clean);
}

/* A line as it is in the cache. */
static void
line_image(
	struct disk *disk,
	uint64_t block,
	uint8_t *data)
{
	struct buf *buffer;

	CHECK(buf_get(disk, block, &buffer) == 0);
	kern_memcpy(data, buffer->b_data, TEST_LINE_BLOCKS * TEST_SECTOR);
	buf_release(buffer);
}

/*
 * A partition of a partition is given up alone: the dirty lines of the
 * partitions beside it, those it shares a line with too, and of another disk
 * stay as they are and are written later.
 */
static void
scenario_line_discard_neighbours(void)
{
	static uint8_t before[6][TEST_LINE_BLOCKS * TEST_SECTOR];
	static uint8_t now[TEST_LINE_BLOCKS * TEST_SECTOR];
	static const uint64_t lines[4] = { 720, 800, 904, 952 };
	struct buf_left left;
	struct disk *middle;
	struct disk *own;
	struct disk *other;
	struct disk *after;
	struct disk *elsewhere;
	uint64_t clean;
	uint8_t original;
	uint8_t original_after;
	unsigned state;
	unsigned n;

	/* The partition given up begins two levels down, at 804, and ends at 905. */
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	middle = partition("sda1", 100, 1000);
	own = disk_alloc();
	CHECK(own != NULL);
	kern_strcpy(own->d_name, "sda1p1");
	own->d_block_size = TEST_SECTOR;
	own->d_block_count = 101;
	own->d_max_transfer_blocks = 128;
	own->d_ops = volume_disk->d_ops;
	own->d_parent = middle;
	own->d_parent_offset = 704;
	CHECK(disk_create(own) == 0);
	own->d_flags |= DISK_WRITE_CACHED;
	other = partition("sda2", 0, 804);
	after = partition("sda3", 905, 99);

	/* Another disk, dirty at the same block numbers. */
	elsewhere = disk_alloc();
	CHECK(elsewhere != NULL);
	kern_strcpy(elsewhere->d_name, "sdb");
	elsewhere->d_block_size = TEST_SECTOR;
	elsewhere->d_block_count = 2000;
	elsewhere->d_max_transfer_blocks = 128;
	elsewhere->d_ops = volume_disk->d_ops;
	CHECK(disk_create(elsewhere) == 0);
	elsewhere->d_flags |= DISK_WRITE_CACHED;

	clean = dirty_bytes();
	original = image_byte(805);
	original_after = image_byte(904);
	put_on(own, 1, 0, 31);
	put_on(own, 16, 0, 33);
	put_on(own, 100, 0, 36);
	put_on(other, 720, 0, 41);
	put_on(other, 801, 0, 32);
	put_on(after, 0, 0, 42);
	put_on(after, 47, 0, 43);
	put_on(elsewhere, 805, 0, 51);
	put_on(elsewhere, 820, 0, 52);
	for (n = 0; n < 4; n++)
		line_image(volume_disk, lines[n], before[n]);
	line_image(elsewhere, 800, before[4]);
	line_image(elsewhere, 816, before[5]);

	state = own->d_state;
	own->d_state = state + 1U;
	kern_memset(&left, 0, sizeof(left));
	given_up_lost(own, &left, clean + 6U * TEST_LINE_BLOCKS * TEST_SECTOR);
	CHECK(left.metadata == 3U * TEST_SECTOR);
	own->d_state = state;

	/* Not a byte of the others changed. */
	line_image(volume_disk, 720, now);
	CHECK(kern_memcmp(now, before[0], sizeof(now)) == 0);
	line_image(volume_disk, 952, now);
	CHECK(kern_memcmp(now, before[3], sizeof(now)) == 0);
	line_image(volume_disk, 800, now);
	CHECK(kern_memcmp(now, before[1], 4U * TEST_SECTOR) == 0);
	line_image(volume_disk, 904, now);
	CHECK(kern_memcmp(now + TEST_SECTOR, before[2] + TEST_SECTOR, sizeof(now) - TEST_SECTOR) == 0);
	line_image(elsewhere, 800, now);
	CHECK(kern_memcmp(now, before[4], sizeof(now)) == 0);
	line_image(elsewhere, 816, now);
	CHECK(kern_memcmp(now, before[5], sizeof(now)) == 0);
	CHECK(image_byte(805) == original && image_byte(904) == original_after);

	/* They are written later, and what was given up never is. */
	CHECK(sync_of(elsewhere) == 0);
	CHECK(image_byte(805) == 51 && image_byte(820) == 52);
	CHECK(sync_of(other) == 0 && sync_of(after) == 0);
	CHECK(image_byte(720) == 41 && image_byte(801) == 32);
	CHECK(image_byte(905) == 42 && image_byte(952) == 43);
	CHECK(image_byte(904) == original_after);
	CHECK(dirty_bytes() == clean);
}

/* The writes of a partition that shares a line take its own blocks alone. */
static void
scenario_left_edge(void)
{
	struct buf_left left;
	struct disk *own;
	struct disk *other;
	uint8_t original;
	unsigned count;

	edge_disks(1, &own, &other);
	original = image_byte(801);
	put_on(own, 1, 0, 31);
	put_on(other, 801, 0, 32);
	count = write_requests;

	buf_write_left(own, BUF_LAST_WRITE_MS, &left);
	CHECK(write_requests - count == 1 && write_log[count % TEST_WRITE_LOG] == 805);
	CHECK(image_byte(805) == 31 && image_byte(801) == original);
	CHECK(left.ended == 0 && left.failed == 0);
	CHECK(sync_of(other) == 0);
	CHECK(image_byte(801) == 32);
}

/* A line that failed is tried again by the writes that come later. */
static void
scenario_left_again(void)
{
	struct buf_left left;
	uint64_t clean;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 2);
	bad(left_line(0), 1);

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(left.failed == 1 && image_byte(left_line(1)) == 2);
	bad(left_line(0), 0);

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(left.failed == 0 && left.ended == 0 && image_byte(left_line(0)) == 1);
	given_up(volume_disk, &left, clean);
	CHECK(left.metadata == 0);
}

/* Lines refused for want of memory, or as busy, do not ask the disk whether it is there. */
static void
scenario_left_busy_many(void)
{
	static const int refusals[2] = { ENOMEM, EBUSY };
	struct buf_left left;
	uint64_t clean;
	unsigned reads;
	unsigned form;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (form = 0; form < 2; form++) {
		clean = dirty_bytes();
		dirty_lines(left_line(form * 100U), 40);
		write_error = refusals[form];
		reads = read_requests;

		buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
		CHECK(read_requests == reads && left.ended == 0);
		write_error = 0;
		given_up(volume_disk, &left, clean);
	}
}

/*
 * The disk is asked once when many lines fail with nothing written, and not
 * at all once a write has worked.
 */
static void
scenario_left_probe_once(void)
{
	struct buf_left left;
	uint64_t clean;
	unsigned reads;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 40);
	for (n = 0; n < 40; n++)
		bad(left_line(n), 1);
	reads = read_requests;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(read_requests - reads == 1 && left.ended == 0);
	given_up(volume_disk, &left, clean);

	dirty_lines(left_line(100), 12);
	for (n = 101; n < 112; n++)
		bad(left_line(n), 1);
	read_error = EIO;
	reads = read_requests;

	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(read_requests == reads && left.ended == 0 && left.failed == 11);
	CHECK(image_byte(left_line(100)) == 1);
	read_error = 0;
	given_up(volume_disk, &left, clean);
}

/* A read that fails at one end of a partition is not tried at its other end. */
static void
scenario_line_discard_edge_both(void)
{
	struct buf_left left;
	struct disk *own;
	struct disk *before;
	struct disk *after;
	uint8_t first;
	uint8_t second;
	unsigned reads;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	own = partition("sda1", 804, 40);
	before = partition("sda2", 0, 804);
	after = partition("sda3", 844, 100);
	first = image_byte(805);
	second = image_byte(841);
	put_on(own, 1, 0, 31);
	put_on(own, 37, 0, 33);
	put_on(before, 801, 0, 32);
	put_on(after, 1, 0, 34);
	kern_memset(&left, 0, sizeof(left));
	read_error = EIO;
	reads = read_requests;

	ANSWER(buf_discard_dirty(own, &left), 0);
	CHECK(read_requests - reads == 1 && left.ended == BUF_LEFT_TIME);
	read_error = 0;
	CHECK(sync_of(before) == 0 && sync_of(after) == 0);
	CHECK(image_byte(801) == 32 && image_byte(845) == 34);
	CHECK(image_byte(805) == first && image_byte(841) == second);
}

/* A line whose dirty blocks are all the neighbour's keeps the failures counted for them. */
static void
scenario_line_discard_keep_count(void)
{
	struct buf_left left;
	struct disk *own;
	struct disk *other;
	struct buf *buffer;
	unsigned failures[2];

	edge_disks(1, &own, &other);
	put_on(other, 801, 0, 32);
	bad(801, 1);
	CHECK(sync_of(other) == EIO);
	CHECK(buf_get(volume_disk, 800, &buffer) == 0);
	failures[0] = buffer->b_failures[0];
	failures[1] = buffer->b_failures[1];
	buf_release(buffer);
	CHECK(failures[0] + failures[1] != 0);

	kern_memset(&left, 0, sizeof(left));
	ANSWER(buf_discard_dirty(own, &left), 0);
	CHECK(buf_get(volume_disk, 800, &buffer) == 0);
	CHECK(buffer->b_failures[0] == failures[0] && buffer->b_failures[1] == failures[1]);
	buf_release(buffer);
	bad(801, 0);
	CHECK(sync_of(other) == 0);
}

/* Three partitions: the middle one's ends lie inside lines it shares. */
static void
range_disks(
	struct disk **own,
	struct disk **before,
	struct disk **after)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	*own = partition("sda1", 804, 40);
	*before = partition("sda2", 0, 804);
	*after = partition("sda3", 844, 100);
}

/* A range gives up its own blocks of the lines it shares with its neighbours. */
static void
scenario_range_discard_edge(void)
{
	struct buf_left left;
	struct disk *own;
	struct disk *before;
	struct disk *after;
	uint64_t clean;
	uint8_t first;
	uint8_t second;

	range_disks(&own, &before, &after);
	clean = dirty_bytes();
	first = image_byte(805);
	second = image_byte(843);
	put_on(own, 1, 0, 31);
	put_on(own, 39, 5, 33);
	put_on(before, 801, 0, 32);
	put_on(after, 0, 0, 34);

	kern_memset(&left, 0, sizeof(left));
	ANSWER(buf_discard_range(own, 0, 40, &left), 0);
	CHECK(left.metadata == TEST_SECTOR && left.content == TEST_SECTOR);
	CHECK(disk_byte(own, 1) == first && disk_byte(own, 39) == second);
	CHECK(disk_byte(before, 801) == 32 && disk_byte(after, 0) == 34);

	/* The neighbours' blocks are written later, the given-up ones never. */
	CHECK(sync_of(before) == 0 && sync_of(after) == 0);
	CHECK(image_byte(801) == 32 && image_byte(844) == 34);
	CHECK(image_byte(805) == first && image_byte(843) == second);
	CHECK(dirty_bytes() == clean);
}

/* Dirty, pinned and clean lines of a range alone all leave the cache. */
static void
scenario_range_discard_lines(void)
{
	static uint8_t data[TEST_SECTOR];
	struct bufcache_stats stats;
	struct buf_left left;
	uint64_t clean;
	uint64_t buffers;
	uint8_t first;
	uint8_t second;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	first = image_byte(left_line(0));
	second = image_byte(left_line(1));

	/* One line dirty, one pinned, two only read, one of them changed on the disk since. */
	put_block(left_line(0), 0, 31);
	kern_memset(data, 32, sizeof(data));
	CHECK(buf_write_pinned(volume_disk, left_line(1), 1, data, 7) == 0);
	CHECK(disk_read(volume_disk, left_line(2), 1, data) == 0);
	CHECK(disk_read(volume_disk, left_line(3), 1, data) == 0);
	image[left_line(2) * TEST_SECTOR] = 33;

	buf_get_stats(&stats);
	buffers = stats.buffers;
	kern_memset(&left, 0, sizeof(left));
	ANSWER(buf_discard_range(volume_disk, left_line(0), 3U * TEST_LINE_BLOCKS, &left), 0);
	buf_get_stats(&stats);
	CHECK(buffers - stats.buffers == 3);
	CHECK(dirty_bytes() == clean);
	CHECK(disk_byte(volume_disk, left_line(2)) == 33);
	CHECK(disk_byte(volume_disk, left_line(0)) == first);
	CHECK(disk_byte(volume_disk, left_line(1)) == second);

	ANSWER(buf_discard_range(volume_disk, left_line(0), 0, &left), EINVAL);
}

/* A range inside one line gives up its blocks and leaves the others to be written. */
static void
scenario_range_discard_inside(void)
{
	struct buf_left left;
	uint8_t original;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	original = image_byte(TEST_LINE + 2U);
	put_block(TEST_LINE, 0, 31);
	put_block(TEST_LINE + 2U, 0, 32);
	put_block(TEST_LINE + 4U, 0, 33);

	kern_memset(&left, 0, sizeof(left));
	ANSWER(buf_discard_range(volume_disk, TEST_LINE + 2U, 2, &left), 0);
	CHECK(left.metadata == TEST_SECTOR);
	CHECK(sync_of(volume_disk) == 0);
	CHECK(image_byte(TEST_LINE) == 31 && image_byte(TEST_LINE + 4U) == 33);
	CHECK(image_byte(TEST_LINE + 2U) == original);
	CHECK(disk_byte(volume_disk, TEST_LINE + 2U) == original);
}

/* A line in use, busy or only referenced, is left, and the other lines go. */
static void
scenario_range_discard_busy(void)
{
	struct buf_left left;
	uint64_t clean;
	uint64_t first;
	unsigned form;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (form = 0; form < 2; form++) {
		clean = dirty_bytes();
		first = left_line(form * 10U);
		dirty_lines(first, 3);
		CHECK(buf_get(volume_disk, first + TEST_LINE_BLOCKS, &held_line) == 0);

		/* The second time the line is only referenced, not busy. */
		if (form == 1)
			held_line->b_busy = 0;

		kern_memset(&left, 0, sizeof(left));
		ANSWER(buf_discard_range(volume_disk, first, 3U * TEST_LINE_BLOCKS, &left), EBUSY);
		CHECK(dirty_bytes() == clean + TEST_LINE_BLOCKS * TEST_SECTOR);
		CHECK((held_line->b_flags & BUF_DIRTY) != 0);
		CHECK(((uint8_t *)held_line->b_data)[0] == 2);
		CHECK(left.metadata == 2U * TEST_SECTOR);
		buf_release(held_line);

		ANSWER(buf_discard_range(volume_disk, first, 3U * TEST_LINE_BLOCKS, &left), 0);
		CHECK(left.metadata == 3U * TEST_SECTOR);
		CHECK(dirty_bytes() == clean);
	}
}

/* A failed read at one end of a range is not tried again by a later call. */
static void
scenario_range_discard_bad_read(void)
{
	struct buf_left left;
	struct disk *own;
	struct disk *before;
	struct disk *after;
	uint8_t first;
	uint8_t second;
	unsigned reads;

	range_disks(&own, &before, &after);
	first = image_byte(805);
	second = image_byte(841);
	put_on(own, 1, 0, 31);
	put_on(own, 37, 0, 33);
	put_on(before, 801, 0, 32);
	put_on(after, 1, 0, 35);
	kern_memset(&left, 0, sizeof(left));
	read_error = EIO;
	reads = read_requests;

	ANSWER(buf_discard_range(own, 0, 4, &left), 0);
	ANSWER(buf_discard_range(own, 36, 4, &left), 0);
	CHECK(read_requests - reads == 1 && left.ended == BUF_LEFT_TIME);
	read_error = 0;

	/* The blocks come from the disk once the neighbours' blocks are written. */
	CHECK(sync_of(before) == 0 && sync_of(after) == 0);
	CHECK(image_byte(801) == 32 && image_byte(845) == 35);
	CHECK(image_byte(805) == first && image_byte(841) == second);
	CHECK(disk_byte(own, 1) == first && disk_byte(own, 37) == second);
}

/* A disk whose medium is gone is not asked to give up anything. */
static void
scenario_range_discard_gone(void)
{
	struct buf_left left;
	uint64_t clean;
	int error;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	clean = dirty_bytes();
	dirty_lines(TEST_LINE, 2);
	disk_media_revoke(volume_disk);

	kern_memset(&left, 0, sizeof(left));
	error = buf_discard_range(volume_disk, TEST_LINE, 2U * TEST_LINE_BLOCKS, &left);
	CHECK(error != 0);
	CHECK(dirty_bytes() == clean + 2U * TEST_LINE_BLOCKS * TEST_SECTOR);
	CHECK(left.metadata == 0 && left.content == 0 && left.journal == 0 && left.ended == 0);
}

/*
 * Mounts the volume, commits a directory, makes another that no commit
 * seals, and writes a neighbour's block into two lines the journal holds; the
 * image after the commit is kept in range_before.
 */
static void
journal_lines(
	uint64_t *blocks)
{
	struct disk *whole;
	struct buf *buffer;
	uint64_t line;
	uint32_t idle;
	unsigned found;
	unsigned bit;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	whole = volume_disk->d_parent;
	volume_mount(0);
	make_directory(volume->m_root, "a", NULL);
	ANSWER(mount_sync_all(), 0);
	CHECK(image_bytes <= sizeof(range_before));
	kern_memcpy(range_before, image, image_bytes);
	make_directory(volume->m_root, "b", NULL);

	/* Finds two lines that the journal pins and that have a block of no write. */
	found = 0;
	for (line = 0; line < whole->d_block_count && found < 2; line += TEST_LINE_BLOCKS) {
		CHECK(buf_get(whole, line, &buffer) == 0);
		idle = ~(buffer->b_metadata | buffer->b_unjournaled) & 0xffU;
		if (buffer->b_journal_pin != 0 && idle != 0) {
			bit = 0;
			while ((idle & (1U << bit)) == 0)
				bit++;
			blocks[found] = line + bit - partition_shift;
			found++;
		}
		buf_release(buffer);
	}
	CHECK(found == 2);

	put_block(blocks[0], 0, 77);
	put_block(blocks[1], 0, 77);
}

/* A journal discarded without a commit keeps the neighbours' blocks of its lines. */
static void
scenario_range_discard_journal(void)
{
	uint64_t blocks[2];
	unsigned n;

	journal_lines(blocks);

	/* The volume goes without the commit that an unmount makes first. */
	volume->m_type->unmount(volume);
	ANSWER(buf_sync(volume_disk), 0);
	CHECK(image_byte(blocks[0]) == 77 && image_byte(blocks[1]) == 77);

	/* Nothing of the journal reached the disk beside the two blocks. */
	for (n = 0; n < 2; n++)
		kern_memcpy(image + blocks[n] * TEST_SECTOR,
		    range_before + blocks[n] * TEST_SECTOR, TEST_SECTOR);
	CHECK(kern_memcmp(range_before, image, image_bytes) == 0);
}

/* A disk that stopped answering is read once for the whole journal. */
static void
scenario_range_discard_journal_read(void)
{
	uint64_t blocks[2];
	unsigned reads;

	journal_lines(blocks);
	read_error = EIO;
	reads = read_requests;
	volume->m_type->unmount(volume);
	CHECK(read_requests - reads == 1);
	read_error = 0;
}

/* The sectors of the volume that the commit under way holds, their bytes, and its shared lines. */
static uint64_t sealed_sectors[256];
static uint8_t sealed_bytes[256][TEST_SECTOR];
static unsigned sealed_count;
static unsigned sealed_shared;

/* Tells whether the commit under way holds a sector of the volume. */
static int
sealed_holds(
	uint64_t sector)
{
	unsigned n;

	for (n = 0; n < sealed_count; n++) {
		if (sealed_sectors[n] == sector)
			return 1;
	}
	return 0;
}

/*
 * Runs as a commit writes its slot: notes what the commit holds, makes a
 * directory in the transaction after it, and makes the homes of both bad.
 * Where the commit has zeroes and the disk too, the disk gets the bytes of a
 * file that had the block before.
 */
static void
next_transaction(void)
{
	struct buf *buffer;
	uint64_t sector;
	unsigned held;
	unsigned bit;
	unsigned n;

	/* Notes the sectors that the commit pinned. */
	for (buffer = volume_disk->d_parent->d_dirty_buffers; buffer != NULL; buffer = buffer->b_device_dirty_next) {
		for (bit = 0; buffer->b_journal_pin != 0 && bit < TEST_LINE_BLOCKS; bit++) {
			if ((buffer->b_metadata & (1U << bit)) == 0)
				continue;
			CHECK(sealed_count < 256);
			sector = buffer->b_block + bit - partition_shift;
			sealed_sectors[sealed_count] = sector;
			kern_memcpy(sealed_bytes[sealed_count], (uint8_t *)buffer->b_data + bit * TEST_SECTOR, TEST_SECTOR);
			sealed_count++;
		}
	}

	/* Leaves an old file's bytes where only the commit makes zeroes. */
	for (n = 0; n < sealed_count; n++) {
		for (bit = 0; bit < TEST_SECTOR; bit++) {
			if (sealed_bytes[n][bit] != 0 || image[sealed_sectors[n] * TEST_SECTOR + bit] != 0)
				break;
		}
		if (bit == TEST_SECTOR)
			kern_memset(image + sealed_sectors[n] * TEST_SECTOR, 0xee, TEST_SECTOR);
	}

	make_directory(volume->m_root, "c", NULL);

	/* Counts the lines that hold blocks of the commit beside new ones, and makes every home bad. */
	for (buffer = volume_disk->d_parent->d_dirty_buffers; buffer != NULL; buffer = buffer->b_device_dirty_next) {
		held = 0;
		for (bit = 0; buffer->b_journal_pin != 0 && bit < TEST_LINE_BLOCKS; bit++) {
			if ((buffer->b_metadata & (1U << bit)) == 0)
				continue;
			sector = buffer->b_block + bit - partition_shift;
			held |= sealed_holds(sector) ? 1U : 2U;
			bad(sector, 1);
		}
		if (held == 3U)
			sealed_shared++;
	}
}

/*
 * A volume stops as a commit's homes cannot be written, while the next
 * transaction shares a line with that commit.  The discard of the next one
 * leaves no pin behind, so that the replay of the commit reaches the disk
 * before the journal says that it was applied.
 */
static void
scenario_range_discard_stale_pin(void)
{
	static uint8_t data[TEST_SECTOR];
	struct buf *buffer;
	uint64_t sector;
	unsigned missing;
	unsigned n;

	volume_mount(0);
	make_directory(volume->m_root, "a", NULL);
	ANSWER(mount_sync_all(), 0);
	make_directory(volume->m_root, "b", NULL);
	during_write = next_transaction;
	ANSWER(mount_sync_all(), EIO);
	CHECK(sealed_count != 0 && sealed_shared != 0);

	/* The volume goes; no line stays pinned for a journal that is gone. */
	volume->m_type->unmount(volume);
	n = 0;
	for (buffer = volume_disk->d_parent->d_dirty_buffers; buffer != NULL; buffer = buffer->b_device_dirty_next) {
		if (buffer->b_journal_pin != 0)
			n++;
	}
	printf("lines still pinned: %u\n", n);

	/* The disk writes again, and the next mount replays the commit. */
	for (sector = 0; sector < TEST_BAD_SECTORS; sector++)
		bad(sector, 0);
	remount_volume();
	ANSWER(disk_sync(volume_disk), 0);

	/* What the volume reads of the commit is on the disk. */
	missing = 0;
	for (n = 0; n < sealed_count; n++) {
		CHECK(disk_read(volume_disk, sealed_sectors[n], 1, data) == 0);
		if (kern_memcmp(data, image + sealed_sectors[n] * TEST_SECTOR, TEST_SECTOR) != 0)
			missing++;
	}
	printf("sectors of the commit that are not on the disk: %u\n", missing);
	CHECK(missing == 0);
	CHECK(have_directory("b") && !have_directory("c"));

	/* Nothing keeps the disk's lines from being dropped. */
	volume->m_type->unmount(volume);
	ANSWER(buf_invalidate_disk(volume_disk, 0), 0);
}

/*
 * Blocks given up while the disk did not read are read from it by the next
 * reader, although their line still waits for a neighbour's block: a reader
 * gets the disk's bytes or the failure, never what was given up.
 */
static void
scenario_range_discard_reread(void)
{
	static uint8_t line[TEST_LINE_BLOCKS * TEST_SECTOR];
	struct buf_left left;
	uint8_t original;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	original = image_byte(TEST_LINE + 2U);
	put_block(TEST_LINE + 2U, 0, 31);
	put_block(TEST_LINE + 4U, 0, 32);

	kern_memset(&left, 0, sizeof(left));
	read_error = EIO;
	ANSWER(buf_discard_range(volume_disk, TEST_LINE + 2U, 1, &left), 0);

	/* The failing disk fails the given-up block's reader, not the neighbour's. */
	ANSWER(disk_read(volume_disk, TEST_LINE + 2U, 1, line), EIO);
	CHECK(disk_byte(volume_disk, TEST_LINE + 4U) == 32);
	put_block(TEST_LINE + 5U, 0, 33);
	read_error = 0;

	/* One block and the whole line read as the disk has them. */
	CHECK(disk_byte(volume_disk, TEST_LINE + 2U) == original);
	ANSWER(disk_read(volume_disk, TEST_LINE, TEST_LINE_BLOCKS, line), 0);
	CHECK(line[2U * TEST_SECTOR] == original && line[4U * TEST_SECTOR] == 32 && line[5U * TEST_SECTOR] == 33);

	CHECK(sync_of(volume_disk) == 0);
	CHECK(image_byte(TEST_LINE + 2U) == original);
	CHECK(image_byte(TEST_LINE + 4U) == 32 && image_byte(TEST_LINE + 5U) == 33);
}

/* The driver of the wide disk: every request succeeds. */
static const struct disk_ops wide_ops = {
	.submit = wide_submit
};

/* Moves the data of a request of the wide disk. */
static int
wide_submit(
	struct disk *disk,
	struct bio *bio)
{
	uint8_t *memory;
	size_t offset;
	size_t bytes;
	size_t done;
	size_t part;
	uint32_t index;

	(void)disk;
	bytes = 0;
	if (bio->b_op != BIO_FLUSH) {
		bytes = (size_t)bio->b_block_count * TEST_SECTOR;
		offset = (size_t)bio->b_mapped_block * TEST_SECTOR;
		if (bio->b_pages == NULL) {
			wide_move(bio->b_op, offset, bio->b_data, bytes);
		} else {
			done = 0;
			for (index = 0; index < bio->b_page_count; index++) {
				memory = hal_pmem_to_kernel(bio->b_pages[index]);
				part = bytes - done;
				if (part > KERN_PAGE_SIZE)
					part = KERN_PAGE_SIZE;
				wide_move(bio->b_op, offset + done, memory, part);
				done += part;
			}
		}
	}
	bio_complete(bio, 0, bytes);
	return 0;
}

/* Copies between memory and the wide disk, whose blocks past the stored ones read as zero. */
static void
wide_move(
	enum bio_op op,
	size_t offset,
	uint8_t *memory,
	size_t bytes)
{
	size_t stored;

	if (op == BIO_WRITE) {
		CHECK(offset + bytes <= sizeof(wide_stored));
		kern_memcpy(wide_stored + offset, memory, bytes);
		return;
	}

	stored = 0;
	if (offset < sizeof(wide_stored))
		stored = sizeof(wide_stored) - offset;
	if (stored > bytes)
		stored = bytes;
	kern_memset(memory, 0, bytes);
	if (stored != 0)
		kern_memcpy(memory, wide_stored + offset, stored);
}

/* Makes the wide disk, which writes through the cache. */
static struct disk *
wide_disk(void)
{
	struct disk *disk;

	disk = disk_alloc();
	CHECK(disk != NULL);
	kern_strcpy(disk->d_name, "sdb");
	disk->d_block_size = TEST_SECTOR;
	disk->d_block_count = WIDE_BLOCKS;
	disk->d_max_transfer_blocks = 128;
	disk->d_ops = &wide_ops;
	CHECK(disk_create(disk) == 0);
	disk->d_flags |= DISK_WRITE_CACHED;
	return disk;
}

/* The next number of a fixed sequence, below limit. */
static unsigned
drop_random(
	struct drop_model *model,
	unsigned limit)
{
	model->random = model->random * 1103515245U + 12345U;
	return (model->random >> 16) % limit;
}

/* Starts the model on a disk whose lines it covers are clean and zero. */
static void
drop_start(
	struct drop_model *model)
{
	struct bufcache_stats stats;

	kern_memset(model->stored + DROP_BASE * TEST_SECTOR, 0, DROP_BLOCKS * TEST_SECTOR);
	CHECK(buf_sync(model->disk) == 0);
	CHECK(buf_invalidate(model->disk, DROP_BASE, DROP_BLOCKS, BUF_INVALIDATE_DISCARD) == 0);
	buf_get_stats(&stats);
	model->other_buffers = stats.buffers;
	model->other_dirty = stats.dirty_bytes;
	model->random = 12345U;
}

/* Reads one block of a line through the cache. */
static void
drop_read(
	struct drop_model *model,
	unsigned line)
{
	struct drop_line *state;
	struct buf *buffer;
	uint64_t block;
	unsigned offset;

	state = &model->lines[line];
	offset = drop_random(model, TEST_LINE_BLOCKS);
	block = DROP_BASE + (uint64_t)line * TEST_LINE_BLOCKS;
	CHECK(buf_get(model->disk, block, &buffer) == 0);
	if (!state->cached) {
		state->cached = 1;
		state->cache_value = state->disk_value;
	}
	CHECK(((uint8_t *)buffer->b_data)[offset * TEST_SECTOR] == state->cache_value);
	buf_release(buffer);
}

/* Writes a whole line through the cache, pinned by the journal's tag 7 or not. */
static void
drop_write(
	struct drop_model *model,
	unsigned line,
	int pinned)
{
	static uint8_t data[TEST_LINE_BLOCKS * TEST_SECTOR];
	struct drop_line *state;
	uint64_t block;

	state = &model->lines[line];
	block = DROP_BASE + (uint64_t)line * TEST_LINE_BLOCKS;
	model->value = (uint8_t)(model->value % 200U + 1U);
	kern_memset(data, model->value, sizeof(data));
	if (pinned) {
		CHECK(buf_write_pinned(model->disk, block, TEST_LINE_BLOCKS, data, 7) == 0);
		state->pinned = 1;
	} else {
		CHECK(disk_write(model->disk, block, TEST_LINE_BLOCKS, data) == 0);
	}
	state->cached = 1;
	state->dirty = 1;
	state->cache_value = model->value;
}

/* Lets the journal's pin of a line go. */
static void
drop_unpin(
	struct drop_model *model,
	unsigned line)
{
	uint64_t block;

	block = DROP_BASE + (uint64_t)line * TEST_LINE_BLOCKS;
	CHECK(buf_unpin(model->disk, block, TEST_LINE_BLOCKS, 7, NULL) == 0);
	model->lines[line].pinned = 0;
}

/* Holds a line by a reference alone, or lets a held one go. */
static void
drop_hold(
	struct drop_model *model,
	unsigned line)
{
	struct drop_line *state;
	uint64_t block;

	state = &model->lines[line];
	if (state->held != NULL) {
		buf_release(state->held);
		state->held = NULL;
		return;
	}

	block = DROP_BASE + (uint64_t)line * TEST_LINE_BLOCKS;
	CHECK(buf_get(model->disk, block, &state->held) == 0);
	state->held->b_busy = 0;
	if (!state->cached) {
		state->cached = 1;
		state->cache_value = state->disk_value;
	}
}

/* Invalidates a range and works out from the model what must come of it. */
static void
drop_invalidate(
	struct drop_model *model)
{
	struct drop_line *state;
	uint64_t first;
	uint64_t count;
	uint64_t start;
	unsigned flags;
	unsigned line;
	int busy;
	int expected;

	/*
	 * A wide range covers so many lines that one of them is nearly always
	 * held or pinned; half the time every one is let go first.
	 */
	if (model->wide && drop_random(model, 2) != 0) {
		for (line = 0; line < DROP_LINES; line++) {
			if (model->lines[line].held != NULL)
				drop_hold(model, line);
			drop_unpin(model, line);
		}
	}

	/* Chooses the range: any blocks of the lines, or all from a line on. */
	if (model->wide) {
		first = 0;
		if (drop_random(model, 2) != 0)
			first = DROP_BASE + (uint64_t)drop_random(model, DROP_LINES) * TEST_LINE_BLOCKS;
		count = WIDE_BLOCKS - first;
	} else {
		first = DROP_BASE + drop_random(model, DROP_BLOCKS);
		count = 1U + drop_random(model, 100);
		if (first + count > DROP_BASE + DROP_BLOCKS)
			count = DROP_BASE + DROP_BLOCKS - first;
	}
	flags = 0;
	if (drop_random(model, 2) != 0)
		flags = BUF_INVALIDATE_DISCARD;

	/* Without a discard every line but a pinned one is written first. */
	for (line = 0; line < DROP_LINES && flags == 0; line++) {
		state = &model->lines[line];
		if (state->cached && state->dirty && !state->pinned) {
			state->disk_value = state->cache_value;
			state->dirty = 0;
		}
	}

	/* A held line stays, and without a discard a dirty one. */
	busy = 0;
	for (line = 0; line < DROP_LINES; line++) {
		state = &model->lines[line];
		start = DROP_BASE + (uint64_t)line * TEST_LINE_BLOCKS;
		if (!state->cached || start >= first + count || start + TEST_LINE_BLOCKS <= first)
			continue;
		if (state->held != NULL || (flags == 0 && state->dirty)) {
			busy = 1;
			continue;
		}
		state->cached = 0;
		state->dirty = 0;
		state->pinned = 0;
	}

	expected = 0;
	if (busy)
		expected = EBUSY;
	ANSWER(buf_invalidate(model->disk, first, count, flags), expected);
	if (busy)
		model->busy_answers++;
	else
		model->clean_answers++;

	/* What the disk holds is what the model says, whether written or given up. */
	for (line = 0; line < DROP_LINES; line++)
		CHECK(model->stored[(DROP_BASE + (size_t)line * TEST_LINE_BLOCKS) * TEST_SECTOR] ==
		    model->lines[line].disk_value);
}

/* Compares the cache's counts with the model's lines. */
static void
drop_check(
	struct drop_model *model)
{
	struct bufcache_stats stats;
	uint64_t cached;
	uint64_t dirty;
	unsigned line;

	cached = 0;
	dirty = 0;
	for (line = 0; line < DROP_LINES; line++) {
		if (model->lines[line].cached)
			cached++;
		if (model->lines[line].dirty)
			dirty += TEST_LINE_BLOCKS * TEST_SECTOR;
	}
	buf_get_stats(&stats);
	CHECK(stats.buffers == model->other_buffers + cached);
	CHECK(stats.dirty_bytes == model->other_dirty + dirty);
}

/* One operation of the sequence on a line chosen at random. */
static void
drop_step(
	struct drop_model *model)
{
	unsigned choice;
	unsigned line;

	choice = drop_random(model, 10);
	line = drop_random(model, DROP_LINES);
	if (choice < 2)
		drop_read(model, line);
	else if (choice < 4)
		drop_write(model, line, 0);
	else if (choice == 4)
		drop_write(model, line, 1);
	else if (choice == 5)
		drop_unpin(model, line);
	else if (choice == 6)
		drop_hold(model, line);
	else
		drop_invalidate(model);
	drop_check(model);
}

/* Lets everything go and sees every line written and dropped. */
static void
drop_end(
	struct drop_model *model)
{
	unsigned line;

	for (line = 0; line < DROP_LINES; line++) {
		if (model->lines[line].held != NULL)
			drop_hold(model, line);
		drop_unpin(model, line);
	}
	ANSWER(buf_invalidate(model->disk, DROP_BASE, DROP_BLOCKS, 0), 0);
	for (line = 0; line < DROP_LINES; line++) {
		if (model->lines[line].dirty)
			model->lines[line].disk_value = model->lines[line].cache_value;
		model->lines[line].cached = 0;
		model->lines[line].dirty = 0;
		CHECK(model->stored[(DROP_BASE + (size_t)line * TEST_LINE_BLOCKS) * TEST_SECTOR] ==
		    model->lines[line].disk_value);
	}
	drop_check(model);
}

/* Runs the whole sequence. */
static void
drop_run(
	struct drop_model *model)
{
	unsigned step;

	drop_start(model);
	for (step = 0; step < DROP_STEPS; step++)
		drop_step(model);
	drop_end(model);
	printf("invalidations: %u busy, %u clean\n", model->busy_answers, model->clean_answers);
	CHECK(model->busy_answers > 100 && model->clean_answers > 100);
}

/* Ranges that begin and end anywhere in the lines. */
static void
scenario_drop_range(void)
{
	static struct drop_model model;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	model.disk = volume_disk;
	model.stored = image;
	drop_run(&model);
}

/* Ranges from the start of the disk, or from a line of it, to its end. */
static void
scenario_drop_range_wide(void)
{
	static struct drop_model model;

	model.disk = wide_disk();
	model.stored = wide_stored;
	model.wide = 1;
	drop_run(&model);
}

/* One-block ranges of a cache that holds a whole volume, and the whole of it. */
static void
scenario_drop_range_many(void)
{
	struct bufcache_stats stats;
	struct disk *wide;
	struct buf *buffer;
	uint64_t before;
	long began;
	long ranges;
	long whole;
	unsigned n;

	CHECK(buf_set_max_bytes(128U * 1024U * 1024U) == 0);
	CHECK(image_bytes / (TEST_LINE_BLOCKS * TEST_SECTOR) == MANY_LINES);
	CHECK(buf_invalidate_disk(volume_disk, 0) == 0);
	buf_get_stats(&stats);
	before = stats.buffers;

	/* Every line of the volume, then every other one of the first 4096 is dropped. */
	for (n = 0; n < MANY_LINES; n++) {
		CHECK(buf_get(volume_disk, (uint64_t)n * TEST_LINE_BLOCKS, &buffer) == 0);
		buf_release(buffer);
	}
	buf_get_stats(&stats);
	CHECK(stats.buffers == before + MANY_LINES);
	began = clock();
	for (n = 0; n < MANY_RANGES; n++)
		CHECK(buf_invalidate(volume_disk, (uint64_t)n * 2U * TEST_LINE_BLOCKS, 1,
		    BUF_INVALIDATE_DISCARD) == 0);
	ranges = clock() - began;
	buf_get_stats(&stats);
	CHECK(stats.buffers == before + MANY_LINES - MANY_RANGES);
	began = clock();
	ANSWER(buf_invalidate_disk(volume_disk, 0), 0);
	whole = clock() - began;
	buf_get_stats(&stats);
	CHECK(stats.buffers == before);
	printf("%u one-block ranges %ld us, the rest of the disk %ld us\n", MANY_RANGES, ranges, whole);

	/* The wide disk's lines share buckets of the hash table. */
	wide = wide_disk();
	for (n = 0; n < MANY_LINES; n++) {
		CHECK(buf_get(wide, (uint64_t)n * TEST_LINE_BLOCKS, &buffer) == 0);
		buf_release(buffer);
	}
	buf_get_stats(&stats);
	CHECK(stats.buffers == before + MANY_LINES);
	ANSWER(buf_invalidate_disk(wide, 0), 0);
	buf_get_stats(&stats);
	CHECK(stats.buffers == before);
}

/* Where the volume records the generation of an inode of its first group. */
static uint8_t *
recorded_generation(
	uint64_t number)
{
	const uint8_t *super;
	uint32_t inodes;
	uint32_t fragment;

	/* The superblock says where the inodes of the first group begin. */
	super = image + 65536;
	kern_memcpy(&inodes, super + 16, sizeof(inodes));
	kern_memcpy(&fragment, super + 52, sizeof(fragment));

	/* Each takes 256 bytes, and the generation is the word at 80. */
	return image + (uint64_t)inodes * fragment + number * 256 + 80;
}

/* A file that takes the number of a removed one has the next generation, and the disk has it. */
static void
scenario_number_again(void)
{
	struct inode *inode;
	uint64_t number;
	uint32_t generation;

	/* Every free number had a file before, the 41st of its number. */
	generation = 41;
	for (number = 3; number < 32; number++)
		kern_memcpy(recorded_generation(number), &generation, sizeof(generation));

	/* The next file of one of them is the 42nd. */
	volume_mount(0);
	inode = small_file("again", 512, 0x11);
	number = (uint64_t)inode->i_ino;
	inode_release(inode);
	CHECK(number >= 3 && number < 32);
	ANSWER(mount_sync_all(), 0);
	kern_memcpy(&generation, recorded_generation(number), sizeof(generation));
	CHECK(generation == 42);
}

/* A rename to a shorter name reads no byte after the shorter name. */
static void
scenario_rename_shorter(void)
{
	static const char only[1] = { 'a' };
	struct componentname from;
	struct componentname to;

	/* The names agree as far as the shorter one goes. */
	volume_mount(0);
	make_directory(volume->m_root, "abcd", NULL);
	from.cn_nameptr = "abcd";
	from.cn_namelen = 4;
	from.cn_flags = 0;
	to.cn_nameptr = only;
	to.cn_namelen = sizeof(only);
	to.cn_flags = 0;
	ANSWER(inode_rename(volume->m_root, &from, volume->m_root, &to, 0), 0);
	CHECK(have_directory("a"));
	CHECK(!have_directory("abcd"));
}

/* One block the disk refuses does not keep a sync from flushing what it took. */
static void
scenario_sync_flushes_rest(void)
{
	unsigned flushed;

	/* The device has a cache, and one of two blocks is bad. */
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(800, 0, 0x11);
	put_block(1600, 0, 0x22);
	bad(800, 1);

	/* The sync says so, after the flush that makes the other durable. */
	flushed = flushes;
	ANSWER(disk_sync(volume_disk), EIO);
	CHECK(image_byte(1600) == 0x22);
	CHECK(flushes > flushed);
}

/* The page cache's side of a loss: notes the file and why, for the next msync() of it. */
void
vm_object_content_lost(
	struct inode *inode,
	int error)
{
	mapping_lost = inode;
	mapping_error = error;
}

/* A file's barrier, which an msync() calls, answers 0 once the bytes are given up, so the page cache is told. */
static void
scenario_told_mapping(void)
{
	struct inode *a;
	struct file file;
	uint64_t sa;
	unsigned n;

	/* Its bytes are given up at the third sync, and not before. */
	volume_mount(0);
	a = small_file("a", 3000, 1);
	ANSWER(mount_sync_all(), 0);
	sa = small_sector(a, 3000);
	ANSWER(small_write(a, 3000, 2), 0);
	bad(sa + 1, 1);
	for (n = 0; n < 3; n++) {
		CHECK(mapping_lost == NULL);
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}

	/* The barrier finds nothing left to write. */
	kern_memset(&file, 0, sizeof(file));
	file.f_inode = a;
	ANSWER(a->i_fop->fsync(&file), 0);
	CHECK(mapping_lost == a);
	CHECK(mapping_error == EIO);
	inode_release(a);
	ANSWER(unmount("/vol", 0), 0);
}

/* Opens new files until the volume's inode of a number has left the memory, and closes them. */
static void
put_out(
	ino_t number)
{
	static struct inode *opened[TEST_INODES];
	unsigned count;
	unsigned n;
	int there;

	/* A name that was looked up holds its file. */
	namecache_purge_mount(volume);

	/* Each new file takes a free place first, then that of a file nobody uses. */
	count = 0;
	for (;;) {
		there = in_memory(number);
		if (!there)
			break;
		CHECK(count < TEST_INODES);
		CHECK(inode_alloc(volume, &opened[count]) == 0);
		count++;
	}

	/* They are files without a number, which nothing finds again. */
	for (n = 0; n < count; n++)
		inode_release(opened[n]);
}

/* Tells whether the volume's inode of a number is in memory. */
static int
in_memory(
	ino_t number)
{
	struct inode *inode;
	int error;

	error = inode_get(volume, number, &inode);
	if (error != 0)
		return 0;
	inode_release(inode);
	return 1;
}

/* Finds a file of the volume's root by its name, as an open does; the caller releases it. */
static struct inode *
find_file(
	const char *name)
{
	struct componentname component;
	struct inode *found;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	ANSWER(inode_lookup(volume->m_root, &component, &found), 0);
	return found;
}

/* Calls fsync() on a file of the volume's root through a new open of it. */
static int
fsync_opened(
	const char *name)
{
	struct inode *inode;
	struct file file;
	int error;

	inode = find_file(name);
	kern_memset(&file, 0, sizeof(file));
	file.f_inode = inode;
	file.f_vm_inode = inode;
	file.f_ops = inode->i_fop;
	file.f_write_error_cursor = io_error_open(&inode->i_write_error);
	error = file_fsync(&file);
	inode_release(inode);
	return error;
}

/* A file whose bytes were lost stays in memory until it is told, however many others are read. */
static void
scenario_told_evicted(void)
{
	struct inode *a;
	struct inode *b;
	uint64_t sa;
	ino_t number;
	ino_t other;
	unsigned n;

	/* Its bytes are given up at the third sync; the other file's are not. */
	volume_mount(0);
	a = small_file("a", 3000, 1);
	b = small_file("b", 3000, 1);
	number = a->i_ino;
	other = b->i_ino;
	ANSWER(mount_sync_all(), 0);
	sa = small_sector(a, 3000);
	ANSWER(small_write(a, 3000, 2), 0);
	bad(sa + 1, 1);
	for (n = 0; n < 3; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}
	inode_release(a);
	inode_release(b);

	/* The other one goes first, and the next fsync() of this one says so, once. */
	put_out(other);
	CHECK(in_memory(number));
	ANSWER(fsync_opened("a"), EIO);
	ANSWER(fsync_opened("a"), 0);

	/* Nothing keeps it in memory from then on. */
	put_out(number);
	ANSWER(fsync_opened("a"), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/* A file that is out of memory when its bytes are lost is told when it comes back. */
static void
scenario_told_absent(void)
{
	struct inode *a;
	struct inode *b;
	uint64_t sa;
	ino_t number;
	unsigned n;

	/* The first sync fails, and the file leaves the memory. */
	volume_mount(0);
	a = small_file("a", 3000, 1);
	b = small_file("b", 3000, 1);
	number = a->i_ino;
	ANSWER(mount_sync_all(), 0);
	sa = small_sector(a, 3000);
	ANSWER(small_write(a, 3000, 2), 0);
	bad(sa + 1, 1);
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	inode_release(a);
	put_out(number);

	/* The third sync gives its bytes up. */
	for (n = 0; n < 2; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}
	pass_time(5000);
	ANSWER(mount_sync_all(), 0);
	CHECK(!in_memory(number));

	/* Only its own fsync() says so, once. */
	inode_release(b);
	ANSWER(fsync_opened("b"), 0);
	ANSWER(fsync_opened("a"), EIO);
	ANSWER(fsync_opened("a"), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/* A file with a failure nobody was told of gives its place when there is no other. */
static void
scenario_told_full(void)
{
	struct inode *a;
	ino_t number;

	volume_mount(0);
	a = small_file("a", 3000, 1);
	number = a->i_ino;
	ANSWER(mount_sync_all(), 0);
	io_error_record(&a->i_write_error, EIO);
	inode_release(a);
	put_out(number);
	ANSWER(unmount("/vol", 0), 0);
}

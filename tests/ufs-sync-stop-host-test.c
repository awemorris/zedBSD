/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's UFS on the host while its disk fails, and looks at what
 * the syncs, the unmount and the shutdown answer.
 *
 * The sources src/kern/fs/ufs.c, src/kern/block/{buf,disk,io}.c,
 * src/kern/vfs/{mount,inode,file,namecache,quota}.c and src/kern/shutdown.c
 * are built as they are and linked with this file.  The disk is an image in
 * memory that mkfs made; a write to it lands at once, and a scenario chooses
 * what its writes and its flushes answer.  The root of the namespace is a
 * stub, and the UFS volume is mounted on /vol.  The disk, the clock and the
 * kernel services around them are in volume-host-harness.inc.
 *
 * The rule every scenario checks: what a volume could not keep is told to a
 * sync(2), an unmount or a shutdown once, and after that they end.
 *
 *   healthy          a volume that works: a directory survives an unmount
 *   commit-sync      sync(2) meets the failure of the journal's commit
 *   commit-umount    the unmount meets it
 *   commit-shutdown  the shutdown meets it
 *   commit-hook      the flusher's commit meets it, and nobody waits for that
 *   commit-worker    the background writer's sync meets it
 *   commit-race      the flusher's commit meets it in the middle of a sync
 *   commit-fsync     an fsync meets it; the next sync(2) still says so
 *   refused          the flush fails, then the disk refuses writes for good
 *   refused-umount   an unmount and a shutdown meet that
 *   refused-plain    the same on a volume without a journal
 *   refused-through  the same on a volume that writes through
 *   fsync-race       that volume stops in the middle of an fsync
 *   refused-hook     the first failure of the flush reaches only the flusher
 *   tail             the tail journal is poisoned
 *   truncate         the disk refuses writes once a truncate has recorded the
 *                    new size
 *   truncate-umount  the unmount is the first to hear of that
 *   truncate-flusher the commit of a truncate fails with only the flusher there
 *   truncate-through the disk refuses the write of the new size, on a volume
 *                    that writes through
 *   truncate-pinned  the journal cannot take one write of a truncate, each in
 *                    turn
 *   truncate-tail    the disk of a volume with the tail journal fails at each
 *                    write or flush of a truncate, once or for good
 *   allocate-through the disk refuses one write of an allocation past the end,
 *                    each in turn, on a volume that writes through
 *   readonly         a read-only mount whose disk fails a flush
 *   failing          a disk that goes on failing without refusing: told each time
 *   two-syncs        another sync hears of the stop while this one writes the pages
 *   readonly-later   the disk is marked read-only after a sync, then unmounted
 *   readonly-later-plain
 *                    the same on a volume without a journal
 *   writes-refused   the writes are refused while the flushes work
 *   writes-refused-plain
 *                    the same on a volume without a journal
 *   writes-refused-through
 *                    the same on a volume that writes through
 *   in-log           a sync runs while the stop is being logged
 *   readonly-log     the log of a read-only mount whose disk refuses a flush
 *   stop-said        a volume that stops says so in the log, once
 *   stop-gone        a volume whose medium is gone says so as well, once
 *   discarded        the page cache's maps of a stopped volume whose journal
 *                    was discarded
 *   unwritten-read   new blocks nothing has written read as zeroes
 *   unwritten-write  a partial write into such a block leaves the rest zero
 *   unwritten-truncate
 *                    a shrink inside such a block clears its tail cleanly
 *   unwritten-reload the same after the inode leaves the cache
 *   unwritten-reused a new file reusing an unlinked inode number reads its own
 *   unwritten-fast   the journal lock is taken on reads only while runs exist
 *   unwritten-readahead
 *                    sequential reads do not prefetch unwritten blocks
 *   unwritten-seal-fail
 *                    a failed seal keeps unwritten blocks reading as zeroes
 *   unwritten-zero-busy
 *                    a disk busy with an old line under the zeroes gets them later
 *   unwritten-close-fail
 *                    an unmount whose last commit fails reads no more
 *   unwritten-close-nomem
 *                    a last commit short of memory stops writes and reads
 *   short-long       commits short of memory for ten minutes keep retrying
 *   short-payload    payload stage ENOMEM for ten minutes with reserve intact
 *   short-seal       seal stage ENOMEM for ten minutes with reserve intact
 *   short-home       home stage ENOMEM for ten minutes with reserve intact
 *   short-stages     each write or allocation of a commit getting ENOMEM
 *   short-then-eio   a device error after ENOMEM stops the volume at once
 *   busy-stages      each request of a commit answering once that the disk is
 *                    busy or late: the next commit goes through, a cut leaves
 *                    what was synced, and only a lost flush stops the volume
 *   busy-gives-up    a disk that stays busy or late stops the volume at the
 *                    third try, and not before ten seconds
 *   busy-recovers    a commit that goes through starts the tries over
 *   busy-begin       a begin short of room waits a busy disk out
 *   busy-begin-stop  and answers EROFS once the volume stopped
 *   busy-unmount     each request of an unmount answering once that the disk is
 *                    busy: the unmount can be made again and nothing is lost
 *   short-retry-gap  a begin waits two seconds with exponential retry gaps
 *   short-writeback  a page write-back allocation does not wait for memory
 *   short-truncate   a truncate waits ten seconds before returning ENOMEM
 *   short-truncate-kill
 *                    a killed thread's truncate gives up at once
 *   short-truncate-total
 *                    the steps of one truncate share its ten-second budget
 *   short-queue      a create waits two seconds and write-back none in queue
 *   short-backpressure
 *                    an unlink waiting on a short worker gives up in ten seconds
 *   short-unmount    an unmount waiting on a short worker gives up cleanly
 *   clean-mark-fails an unmount whose clean mark cannot be written ends
 *   clean-mark-back  an unmount refused at the clean mark takes the mark back
 *   xattr-remove-short
 *                    a removal of extended attributes short of memory changes
 *                    nothing and stops nothing
 *   pinned-whole     a pinned write of several lines changes all of them or none
 *   drop-busy        a journal dropped without a commit waits for a line in use
 *   grown-zeroed     without a journal a grown file's new blocks hold zeroes before its data
 *   journal-once-on-tail      one failed request leaves what each operation answered
 *   journal-deferred-on-tail  the same when groups are written home later
 *   flush-lost-on-tail        a failed flush that loses its writes leaves what was answered
 *   flush-lost-fsync          after a flush of an fsync lost writes, no fsync of the disk succeeds
 *   flush-lost-silent         the same when the flush was one that nobody waited for
 *   flush-lost-errno          which errors of a failed flush count as a loss
 *   flush-lost-after-resume   a flush fails after the driver flushed for a sleep
 *   flush-lost-driver-close   a flush the driver made by itself fails, with and
 *                             without another flush that waits for it
 *   flush-lost-at-boot        a flush fails in the first mount a boot tries
 *   short-close-replay
 *                    every unmount write and flush failing before or after close
 *   short-shutdown   shutdown preparation ends while commits get no memory
 *   short-append     an append that gets no memory does not report success
 *   short-append-cross
 *                    a write crossing a block end grows only by what it answers
 *   short-append-read
 *                    a write whose inode read fails leaves no byte past the end
 *   short-allocate-size
 *                    a failed allocation leaves the file's size unchanged
 *   short-map        a map reads the block pointers without waiting for memory
 *   short-map-partition
 *                    the same on a partition, whose lines are the disk's
 *   short-map-committing
 *                    the same in the middle of the writes of a commit
 *   short-map-no-heap
 *                    the same with the heap refused too
 *   map-read-error   a pointer block the disk cannot read is an error
 *   map-reserve      a map inside an operation takes the operation's lines
 *   short-map-plain  without a journal such a map still waits for memory
 *   short-map-loop   the file system under a disk made of a file still waits
 *   close-fail-remount
 *                    a failed last commit discards uncommitted changes
 *   close-fail-busy  a held cache line keeps unmount busy until released
 *   record-applied-eio
 *                    a journal header write failure stops the volume
 *   open-hook-fail   a journal whose hook fails closes without committing
 *   rename-undo      a rename whose undo fails stops the volume
 *   home-race        a commit's homes are written although a later change
 *                    holds their line, on a partition that shares lines
 *   home-next        the same, with the power gone during the next commit
 *   home-race-aligned, home-next-aligned
 *                    the same on a volume that starts on a page of its disk
 *
 * Build and run it with tests/ufs-sync-stop-host-test.sh.  The last line of
 * a scenario that passes is "NAME: PASS".
 */

#include "volume-host-harness.inc"
#include "volume-host-vm-resize.inc"

#ifndef INODE_DATA_ALLOCATE_WRITEBACK
#define INODE_DATA_ALLOCATE_WRITEBACK	3U
#endif

extern char *getenv(const char *);
extern long write(int, const void *, unsigned long);

/* The most tries a call is given before it is said never to end. */
#define TEST_TRIES	12U

/* The byte of the superblock, on the volume, that marks it clean. */
#define SUPERBLOCK_CLEAN	(65536U + 209U)

/* The most lines a map that does not wait is refused for each level of pointers. */
#define MAP_LEVEL_REFUSALS	6U

/* A pin no commit of the journal takes. */
#define HELD_PIN	UINT64_C(0xfeed000000000000)

/* The place of the superblock on the volume, and of fields in it. */
#define SUPERBLOCK_PLACE	65536U
#define SUPERBLOCK_IBLKNO	16U
#define SUPERBLOCK_FSBTODB	100U

/* The size the truncates cut a file to, inside its first block. */
#define CUT_SIZE	100

/* The size a cut file is grown back to. */
#define GROWN_SIZE	12288

/* The byte the first block of a file to be cut is filled with. */
#define CUT_PATTERN	0xa5U

/* The most places a truncate is given a fault at before it is said never to end. */
#define CUT_FAULTS	256U

/* The bytes of an old owner's line over new blocks: one page. */
#define UNWRITTEN_LINE		4096U

/* The pinned writes the journal takes before one is refused (negative: every one). */
static int pinned_left = -1;

/* Pinned writes before unpinned cache lines are evicted and reads fail (negative: off). */
static int evict_after_pinned = -1;

int __real_buf_write_pinned(struct disk *disk, uint64_t block, uint32_t count, const void *data, uint64_t pin);
int __wrap_buf_write_pinned(struct disk *disk, uint64_t block, uint32_t count, const void *data, uint64_t pin);
int __real_buf_writeback_range(struct disk *disk, uint64_t block, uint32_t count);
int __wrap_buf_writeback_range(struct disk *disk, uint64_t block, uint32_t count);
int __real_buf_unpin(struct disk *disk, uint64_t block, uint32_t count, uint64_t pin, unsigned *kept);
int __wrap_buf_unpin(struct disk *disk, uint64_t block, uint32_t count, uint64_t pin, unsigned *kept);

static void scenario_healthy(void);
static void scenario_commit_sync(void);
static void scenario_commit_umount(void);
static void scenario_commit_shutdown(void);
static void scenario_commit_hook(void);
static void scenario_commit_worker(void);
static void scenario_commit_race(void);
static void scenario_commit_fsync(void);
static void scenario_refused(void);
static void scenario_refused_umount(void);
static void scenario_refused_plain(void);
static void scenario_refused_through(void);
static void scenario_fsync_race(void);
static void scenario_refused_hook(void);
static void scenario_tail(void);
static void scenario_truncate(void);
static void scenario_truncate_umount(void);
static void scenario_truncate_flusher(void);
static void scenario_truncate_through(void);
static void scenario_truncate_pinned(void);
static void scenario_truncate_tail(void);
static void scenario_allocate_through(void);
static int allocate_through_at(unsigned place);
static struct inode *repattern(void);
static void check_grown(const char *what, size_t pattern);
static int truncate_pinned_at(unsigned place);
static int truncate_tail_at(unsigned place, int for_good);
static void make_patterned(struct inode **result);
static void check_cut(const char *what, struct inode *file, off_t size, size_t pattern);
static struct inode *find_file(const char *name);
static void scenario_readonly(void);
static void scenario_failing(void);
static void scenario_two_syncs(void);
static void scenario_readonly_later(void);
static void scenario_readonly_later_plain(void);
static void scenario_writes_refused(void);
static void scenario_writes_refused_plain(void);
static void scenario_writes_refused_through(void);
static void scenario_in_log(void);
static void scenario_readonly_log(void);
static void scenario_stop_said(void);
static void scenario_stop_gone(void);
static void scenario_discarded(void);
static void scenario_unwritten_read(void);
static void scenario_unwritten_write(void);
static void scenario_unwritten_truncate(void);
static void scenario_unwritten_reload(void);
static void scenario_unwritten_reused(void);
static void scenario_unwritten_fast(void);
static void scenario_unwritten_readahead(void);
static void scenario_unwritten_seal_fail(void);
static void scenario_unwritten_zero_busy(void);
static void scenario_unwritten_close_fail(void);
static void scenario_unwritten_close_nomem(void);
static void scenario_short_long(void);
static void scenario_short_payload(void);
static void scenario_short_seal(void);
static void scenario_short_home(void);
static void scenario_short_stages(void);
static void scenario_short_then_eio(void);
static void scenario_busy_stages(void);
static void scenario_busy_gives_up(void);
static void scenario_busy_recovers(void);
static void scenario_busy_begin(void);
static void scenario_busy_begin_stop(void);
static void scenario_busy_unmount(void);
static int busy_stage(const uint8_t *base, uint8_t *cut, int error, unsigned place);
static int busy_unmount_at(const uint8_t *base, int error, unsigned place);
static void busy_ends(void);
static void busy_log(const char *line);
static void busy_passes(void);
static int fill_until_slept(void);
static void scenario_short_retry_gap(void);
static void scenario_short_writeback(void);
static void scenario_short_truncate(void);
static void scenario_short_truncate_kill(void);
static void scenario_short_truncate_total(void);
static void scenario_short_queue(void);
static void scenario_short_backpressure(void);
static void scenario_short_unmount(void);
static void scenario_short_close_replay(void);
static void scenario_short_shutdown(void);
static void scenario_short_append(void);
static void scenario_short_append_cross(void);
static void scenario_short_append_read(void);
static void scenario_short_allocate_size(void);
static void scenario_short_map(void);
static void scenario_short_map_partition(void);
static void scenario_short_map_committing(void);
static void look_while_writing(void);
static void scenario_map_read_error(void);
static void scenario_short_map_no_heap(void);
static void scenario_map_reserve(void);
static void scenario_short_map_plain(void);
static void scenario_short_map_loop(void);
static void scenario_close_fail_remount(void);
static void scenario_close_fail_busy(void);
static void scenario_record_applied_eio(void);
static void scenario_open_hook_fail(void);
static void scenario_rename_undo(void);
static void scenario_home_race(void);
static void scenario_clean_mark_fails(void);
static void scenario_clean_mark_back(void);
static void scenario_xattr_remove_short(void);
static void scenario_pinned_whole(void);
static void scenario_drop_busy(void);
static void scenario_grown_zeroed(void);
static void scenario_journal_once(void);
static void scenario_journal_once_deferred(void);
static void scenario_flush_lost(void);
static void scenario_flush_lost_driver_close(void);
static void scenario_flush_lost_fsync(void);
static void scenario_flush_lost_silent(void);
static void scenario_flush_lost_errno(void);
static void scenario_flush_lost_after_resume(void);
static void flush_lost_start(void);
static void driver_reports_flush(void);
static void driver_loses_cache(void);
static void scenario_flush_lost_at_boot(void);
static void record_ahead_of_homes(const struct bio *bio, int error);
static void release_held_later(void);
static int pinned_write_refused(int reads, int allowed);
static void clean_mark_fails(uint64_t flags, const char *name);
static void clean_mark_back(uint64_t flags, int busy, const char *name);
static void keep_medium(void);
static void change_second(void);
static void change_third(void);
static void change_mode(unsigned which);
static unsigned mode_of(unsigned which);
static void other_sync(void);
static void readonly_later(int flags);
static void writes_refused(int flags);
static void unmount_within(unsigned tries);
static void volume_mount(int flags);
static void unmount_ends(void);
static void make_directory(const char *name);
static int have_directory(const char *name);
static int make_file(const char *name, struct inode **result);
static int fsync_inode(struct inode *inode);
static void lose_directory(void);
static void fail_directory(int landing);
static void stop_volume(void);
static void disk_works(void);
static void disk_restarts(void);
static int disk_lost(void);
static int volume_mount_error(const char *type, const char *name, int flags);
static void memory_back(void);
static void number_name(char *name, char letter, unsigned number);
static int try_mkdir(const char *name);
static void fill_transaction(void);
static void make_spread(void);
static uint8_t pattern_at(off_t at);
static struct inode *make_pattern(const char *name, uint64_t bytes);
static void check_pattern(struct inode *file, off_t length);
static struct inode *make_empty(const char *name);
static void unlink_file(const char *name, int wanted);
static struct inode *make_unwritten(const char *name, uint64_t bytes);
static void check_bytes(struct inode *file, off_t offset, size_t length, off_t data, size_t data_length);
static void truncate_short(int killed);
static void memory_at_times(void);
static void short_again(void);
static void refill(void);
static void queue_behind(void);
static void write_behind(void);
static ssize_t write_short(const char *name, const char *big_name, uint64_t bytes, off_t offset, size_t length);
static void write_read_short(char letter, uint64_t bytes, off_t offset, size_t length, int same_mount);
static void allocate_short(char letter, int deep, int evict, uint64_t length);
static struct inode *make_bytes(const char *name, uint64_t bytes);
static void check_written(struct inode *file, off_t old_size, off_t offset, ssize_t answer);
static void check_zeroes(struct inode *file, off_t from, off_t to);
static void check_grows_zero(struct inode *file, off_t from, off_t to);
static void home_after_seal_flush(const struct bio *bio, int error);
static void change_in_join(void);
static void change_short_in_join(void);
static void change_in_join_once(void);
static void change_in_join_and_hold(void);
static void hold_root_line(void);
static void check_after_failed_close(void);
static uint32_t journal_header_sector(void);
static struct inode *make_in_directory(struct inode *directory, const char *name);
static struct inode *lookup_in(struct inode *directory, const char *name);
static void dump_volume(void);
static void count_wait(void);
static int map_page(struct inode *file, off_t offset, int refuse, uint64_t *sector);
static int stacked_submit(struct disk *disk, struct bio *bio);

uint32_t __wrap_buf_prefetch(struct disk *disk, uint64_t block, uint32_t count);

/* The unwritten runs make_unwritten() allocated on the volume. */
static struct inode_data_extent unwritten_extent[8];
static unsigned unwritten_extents;

/* The sectors a read-ahead asked for, when one did. */
static uint64_t prefetch_block[64];
static uint32_t prefetch_count[64];
static unsigned prefetches;

/* The files make_spread() makes, and whether it did. */
static unsigned spread_count = 256U;
static int spread_made;

/* State for multi-step truncate wait sharing. */
static unsigned passes;
static unsigned refills;
static uint64_t pass_at;
static uint64_t refill_ticks;

/* State for queued begins behind a waiting truncate. */
static struct inode *holed;
static int queued_tried;

/* State for a write queued behind a waiting truncate. */
static struct inode *behind_file;
static off_t behind_offset;
static size_t behind_length;
static ssize_t behind_answer;

/* State for home-stage ENOMEM injection after the seal's second flush. */
static unsigned seal_flushes;

/* The directory name made during teardown in short-close-replay. */
static char late_name[16];

/* The cache line held across a failed last commit in close-fail-busy. */
static struct buf *held_line;

/*
 * Whether the last flush of a commit record failed and none has worked
 * since, how many failed, and the homes written meanwhile.
 */
static int record_unsure;
static unsigned records_unsure;
static unsigned early_homes;

/* When the line in use is let go. */
static uint64_t release_at;

/*
 * What runs once before the next write-back or unpin of a range (NULL:
 * nothing); whether the next unpin answers ENOMEM instead, and how many
 * did; the three files the home scenarios change, and the media the
 * flushes of a commit left.
 */
#define HOME_FILES	3U
#define CUT_MEDIA	16U
static void (*before_home)(void);
static void (*before_unpin)(void);
static int refuse_unpin;
static unsigned refused_unpins;
static char home_file[HOME_FILES][8];
static uint8_t *cut_media[CUT_MEDIA];
static size_t cut_bytes;
static unsigned cut_count;
static int home_next;

/* The waits for memory a map made, and after how many of them memory is back (0: never). */
static unsigned memory_waits;
static unsigned memory_back_after;

/* The lines refused during the last map_page(). */
static uint64_t map_refusals;

/* The file of the volume below that is the disk of the one above, in short-map-loop. */
static struct inode *stacked_file;

/* The driver of that disk. */
static const struct disk_ops stacked_ops = {
	.submit = stacked_submit
};

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "healthy", scenario_healthy },
	{ "commit-sync", scenario_commit_sync },
	{ "commit-umount", scenario_commit_umount },
	{ "commit-shutdown", scenario_commit_shutdown },
	{ "commit-hook", scenario_commit_hook },
	{ "commit-worker", scenario_commit_worker },
	{ "commit-race", scenario_commit_race },
	{ "commit-fsync", scenario_commit_fsync },
	{ "refused", scenario_refused },
	{ "refused-umount", scenario_refused_umount },
	{ "refused-plain", scenario_refused_plain },
	{ "refused-through", scenario_refused_through },
	{ "fsync-race", scenario_fsync_race },
	{ "refused-hook", scenario_refused_hook },
	{ "tail", scenario_tail },
	{ "truncate", scenario_truncate },
	{ "truncate-umount", scenario_truncate_umount },
	{ "truncate-flusher", scenario_truncate_flusher },
	{ "truncate-through", scenario_truncate_through },
	{ "truncate-pinned", scenario_truncate_pinned },
	{ "truncate-tail", scenario_truncate_tail },
	{ "allocate-through", scenario_allocate_through },
	{ "readonly", scenario_readonly },
	{ "failing", scenario_failing },
	{ "two-syncs", scenario_two_syncs },
	{ "readonly-later", scenario_readonly_later },
	{ "readonly-later-plain", scenario_readonly_later_plain },
	{ "writes-refused", scenario_writes_refused },
	{ "writes-refused-plain", scenario_writes_refused_plain },
	{ "writes-refused-through", scenario_writes_refused_through },
	{ "in-log", scenario_in_log },
	{ "readonly-log", scenario_readonly_log },
	{ "stop-said", scenario_stop_said },
	{ "stop-gone", scenario_stop_gone },
	{ "discarded", scenario_discarded },
	{ "unwritten-read", scenario_unwritten_read },
	{ "unwritten-write", scenario_unwritten_write },
	{ "unwritten-truncate", scenario_unwritten_truncate },
	{ "unwritten-reload", scenario_unwritten_reload },
	{ "unwritten-reused", scenario_unwritten_reused },
	{ "unwritten-fast", scenario_unwritten_fast },
	{ "unwritten-readahead", scenario_unwritten_readahead },
	{ "unwritten-seal-fail", scenario_unwritten_seal_fail },
	{ "unwritten-zero-busy", scenario_unwritten_zero_busy },
	{ "unwritten-close-fail", scenario_unwritten_close_fail },
	{ "unwritten-close-nomem", scenario_unwritten_close_nomem },
	{ "short-long", scenario_short_long },
	{ "short-payload", scenario_short_payload },
	{ "short-seal", scenario_short_seal },
	{ "short-home", scenario_short_home },
	{ "short-stages", scenario_short_stages },
	{ "short-then-eio", scenario_short_then_eio },
	{ "busy-stages", scenario_busy_stages },
	{ "busy-gives-up", scenario_busy_gives_up },
	{ "busy-recovers", scenario_busy_recovers },
	{ "busy-begin", scenario_busy_begin },
	{ "busy-begin-stop", scenario_busy_begin_stop },
	{ "busy-unmount", scenario_busy_unmount },
	{ "short-retry-gap", scenario_short_retry_gap },
	{ "short-writeback", scenario_short_writeback },
	{ "short-truncate", scenario_short_truncate },
	{ "short-truncate-kill", scenario_short_truncate_kill },
	{ "short-truncate-total", scenario_short_truncate_total },
	{ "short-queue", scenario_short_queue },
	{ "short-backpressure", scenario_short_backpressure },
	{ "short-unmount", scenario_short_unmount },
	{ "short-close-replay", scenario_short_close_replay },
	{ "short-shutdown", scenario_short_shutdown },
	{ "short-append", scenario_short_append },
	{ "short-append-cross", scenario_short_append_cross },
	{ "short-append-read", scenario_short_append_read },
	{ "short-allocate-size", scenario_short_allocate_size },
	{ "short-map", scenario_short_map },
	{ "short-map-partition", scenario_short_map_partition },
	{ "short-map-committing", scenario_short_map_committing },
	{ "map-read-error", scenario_map_read_error },
	{ "short-map-no-heap", scenario_short_map_no_heap },
	{ "map-reserve", scenario_map_reserve },
	{ "short-map-plain", scenario_short_map_plain },
	{ "short-map-loop", scenario_short_map_loop },
	{ "close-fail-remount", scenario_close_fail_remount },
	{ "close-fail-busy", scenario_close_fail_busy },
	{ "record-applied-eio", scenario_record_applied_eio },
	{ "open-hook-fail", scenario_open_hook_fail },
	{ "rename-undo", scenario_rename_undo },
	{ "home-race", scenario_home_race },
	{ "home-race-aligned", scenario_home_race },
	{ "home-next", scenario_home_race },
	{ "home-next-aligned", scenario_home_race },
	{ "clean-mark-fails", scenario_clean_mark_fails },
	{ "clean-mark-back", scenario_clean_mark_back },
	{ "xattr-remove-short", scenario_xattr_remove_short },
	{ "pinned-whole", scenario_pinned_whole },
	{ "drop-busy", scenario_drop_busy },
	{ "grown-zeroed", scenario_grown_zeroed },
	{ "journal-once-on-tail", scenario_journal_once },
	{ "journal-deferred-on-tail", scenario_journal_once_deferred },
	{ "flush-lost-on-tail", scenario_flush_lost },
	{ "flush-lost-fsync", scenario_flush_lost_fsync },
	{ "flush-lost-silent", scenario_flush_lost_silent },
	{ "flush-lost-errno", scenario_flush_lost_errno },
	{ "flush-lost-after-resume", scenario_flush_lost_after_resume },
	{ "flush-lost-driver-close", scenario_flush_lost_driver_close },
	{ "flush-lost-at-boot", scenario_flush_lost_at_boot },
	{ "flush-lost-at-boot-on-tail", scenario_flush_lost_at_boot }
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

	/* One scenario has its volume on a partition. */
	if (argc > 1 && kern_strcmp(argv[1], "short-map-partition") == 0)
		partition_shift = 8;

	/* The home scenarios have theirs begin inside a page of the disk, unless the name says otherwise. */
	if (argc > 1 &&
	    (kern_strcmp(argv[1], "home-race") == 0 ||
	    kern_strcmp(argv[1], "home-next") == 0))
		partition_shift = 4;
	if (argc > 1 &&
	    (kern_strcmp(argv[1], "home-next") == 0 ||
	    kern_strcmp(argv[1], "home-next-aligned") == 0))
		home_next = 1;

	status = run_scenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]), argc, argv);
	return status;
}

/* A directory made before an unmount is there after the next mount. */
static void
scenario_healthy(void)
{
	volume_mount(0);
	make_directory("kept");
	ANSWER(mount_sync_all(), 0);
	make_directory("later");
	hook(hook_argument);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	CHECK(have_directory("kept"));
	CHECK(have_directory("later"));
	ANSWER(unmount("/vol", 0), 0);
}

/* A sync(2) whose commit fails says so, once; the directory is lost. */
static void
scenario_commit_sync(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	flush_error = EIO;
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);

	/* The disk works again, and takes no writes until it is found anew. */
	disk_works();
	ANSWER(volume_mount_error("ufs", "vol", 0), EROFS);

	/* The directory is not on it. */
	disk_restarts();
	volume_mount(0);
	CHECK(!have_directory("lost"));
}

/* An unmount whose commit fails says so once, and the next one passes. */
static void
scenario_commit_umount(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	flush_error = EIO;
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
}

/* A shutdown whose commit fails says so once, and the next try goes on. */
static void
scenario_commit_shutdown(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	flush_error = EIO;
	ANSWER(system_shutdown_prepare(), EIO);
	ANSWER(system_shutdown_prepare(), 0);
}

/* The flusher's commit has no caller to tell; the next sync(2) says it. */
static void
scenario_commit_hook(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	flush_error = EIO;
	hook(hook_argument);

	/* The disk works again, and the failure is told all the same. */
	disk_works();
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
}

/* The background writer meets the failure first, and does not use it up. */
static void
scenario_commit_worker(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	flush_error = EIO;
	CHECK(mount_sync_backend(volume) != 0);
	ANSWER(mount_sync_backend(volume), 0);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
}

/* The flusher's commit fails while a sync waits for the disk's flush: that sync fails too. */
static void
scenario_commit_race(void)
{
	unsigned before;

	/* Counts the flushes of a sync with nothing to commit; the last is the disk's own. */
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	before = flushes;
	ANSWER(mount_sync_backend(volume), 0);
	CHECK(flushes != before);

	/* The next sync has as many. */
	during_flush_number = flushes + (flushes - before);
	during_flush = lose_directory;
	ANSWER(mount_sync_backend(volume), EIO);
	CHECK(during_flush == NULL);
	ANSWER(mount_sync_backend(volume), 0);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
}

/* An fsync meets the failure first: every fsync fails, and the next sync(2) says it too. */
static void
scenario_commit_fsync(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	flush_error = EIO;
	CHECK(fsync_inode(volume->m_root) != 0);
	CHECK(fsync_inode(volume->m_root) != 0);
	CHECK(mount_sync_all() != 0);
	ANSWER(mount_sync_all(), 0);

	/* A volume that stopped calls no directory durable, after the sync too. */
	ANSWER(fsync_inode(volume->m_root), EROFS);
	unmount_ends();
}

/* A disk that gives up after a failed flush stops the volume, and the syncs end. */
static void
scenario_refused(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	flush_error = EIO;
	refuse_after_flush = 1;
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	CHECK(fsync_inode(volume->m_root) != 0);
	unmount_ends();
}

/* An unmount and then a shutdown that meet the refusal themselves end as well. */
static void
scenario_refused_umount(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	flush_error = EIO;
	refuse_after_flush = 1;
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(system_shutdown_prepare(), EIO);
	ANSWER(system_shutdown_prepare(), 0);
}

/* The same on a volume whose writes are delayed without a journal. */
static void
scenario_refused_plain(void)
{
	volume_mount(MOUNT_NO_JOURNAL);
	make_directory("lost");
	flush_error = EIO;
	refuse_after_flush = 1;
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	CHECK(fsync_inode(volume->m_root) != 0);
	unmount_ends();
}

/* The same on a volume that writes through; an fsync of a directory meets the refusal first. */
static void
scenario_refused_through(void)
{
	volume_mount(MOUNT_WRITE_THROUGH);
	make_directory("made");
	flush_error = EIO;
	refuse_after_flush = 1;
	CHECK(fsync_inode(volume->m_root) != 0);
	CHECK(fsync_inode(volume->m_root) != 0);
	CHECK(fsync_inode(volume->m_root) != 0);
	CHECK(mount_sync_all() != 0);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
}

/* The volume stops while an fsync writes its inode: the fsync does not take the flush as good. */
static void
scenario_fsync_race(void)
{
	struct inode *file;

	volume_mount(MOUNT_WRITE_THROUGH);
	CHECK(make_file("file", &file) == 0);
	during_write = stop_volume;
	CHECK(fsync_inode(file) != 0);
	CHECK(during_write == NULL);
	inode_release(file);
}

/* The flusher's own flush meets the first failure and keeps quiet; the refusal after it is told. */
static void
scenario_refused_hook(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	flush_error = EIO;
	refuse_after_flush = 1;
	(void)bio_flush(volume_disk);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
}

/* A poisoned tail journal is told once, and does not hold the unmount. */
static void
scenario_tail(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);

	/* The change fails after its first write, and what the journal holds is uncertain. */
	fail_directory(1);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	CHECK(fsync_inode(volume->m_root) != 0);
	unmount_ends();
}

/*
 * A truncate has the file's new size once it has recorded it: a disk that
 * refuses what comes after, the zeroes past the new end among it, does not
 * fail the call.  The fsyncs and the next sync(2) say what was not kept, and
 * the unmount seals the commit left over once the disk takes writes again.
 */
static void
scenario_truncate(void)
{
	struct inode *file;

	volume_mount(0);
	make_patterned(&file);

	/* The call succeeds, and the file reads as cut. */
	refused = 1;
	ANSWER(vm_resize_truncate(file, CUT_SIZE), 0);
	check_cut("after the truncate", file, CUT_SIZE, CUT_SIZE);

	/* The loss is told to every fsync, and to one sync(2). */
	ANSWER(fsync_inode(file), EROFS);
	ANSWER(fsync_inode(file), EROFS);
	ANSWER(mount_sync_all(), EROFS);
	ANSWER(mount_sync_all(), 0);
	ANSWER(fsync_inode(file), EROFS);
	inode_release(file);

	/* The disk works again; an fsync after the sync is told once more. */
	disk_works();
	unmount_ends();
	volume_mount(0);
	file = find_file("file");
	check_cut("after the next mount", file, CUT_SIZE, CUT_SIZE);

	/* Grown back, it reads zeroes past the cut. */
	ANSWER(vm_resize_truncate(file, GROWN_SIZE), 0);
	check_cut("grown back", file, GROWN_SIZE, CUT_SIZE);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * With no sync before it, the unmount says what a truncate could not keep,
 * once.  The disk took none of it, so the next mount finds the file as before.
 */
static void
scenario_truncate_umount(void)
{
	struct inode *file;
	off_t before;

	volume_mount(0);
	make_patterned(&file);
	before = file->i_size;
	refused = 1;
	ANSWER(vm_resize_truncate(file, CUT_SIZE), 0);
	inode_release(file);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);

	disk_works();
	volume_mount(0);
	file = find_file("file");
	check_cut("after the next mount", file, before, 4096U);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * A truncate whose commit only the flusher makes, and fails: the call had
 * succeeded, and the next sync(2) says that something was lost.
 */
static void
scenario_truncate_flusher(void)
{
	static uint8_t data[4096];
	struct file open_file;
	struct inode *file;
	off_t before;
	size_t n;

	volume_mount(0);
	make_patterned(&file);
	before = file->i_size;
	ANSWER(vm_resize_truncate(file, CUT_SIZE), 0);
	flush_error = EIO;

	/* Far past any pacing of the interval commits, so that this one is made. */
	ticks += 1000000;
	hook(hook_argument);

	/* The disk works again, and the failure is told all the same. */
	disk_works();
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	ANSWER(fsync_inode(file), EROFS);
	inode_release(file);
	unmount_ends();

	/* Restarts the machine: a disk whose flush failed refuses writable mounts until then. */
	disk_restarts();
	volume_mount(0);
	file = find_file("file");
	/* The loss was told, so the file is the old one or the new one, whole. */
	printf("the next mount finds the size %lld\n", (long long)file->i_size);
	CHECK(file->i_size == CUT_SIZE || file->i_size == before);
	if (file->i_size == CUT_SIZE)
		check_cut("after the next mount", file, CUT_SIZE, CUT_SIZE);

	/* An old file may read zeroes past the size asked: its blocks get them before the commit. */
	if (file->i_size == before) {
		kern_memset(&open_file, 0, sizeof(open_file));
		open_file.f_inode = file;
		open_file.f_ops = file->i_fop;
		CHECK(open_file.f_ops->pread(&open_file, data, sizeof(data), 0) == (ssize_t)sizeof(data));
		for (n = 0; n < sizeof(data); n++)
			CHECK(data[n] == CUT_PATTERN || (n >= CUT_SIZE && data[n] == 0));
	}
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * A volume that writes through meets the refusal as it records the new size:
 * the truncate fails, and the file is as it was.
 */
static void
scenario_truncate_through(void)
{
	struct inode *file;
	off_t before;

	volume_mount(MOUNT_WRITE_THROUGH);
	make_patterned(&file);
	before = file->i_size;

	refused = 1;
	ANSWER(vm_resize_truncate(file, CUT_SIZE), EROFS);
	check_cut("after the truncate", file, before, 4096U);
	inode_release(file);

	/* Nothing of it reaches the disk. */
	disk_works();
	unmount_ends();
	volume_mount(0);
	file = find_file("file");
	check_cut("after the next mount", file, before, 4096U);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * The batched journal refused one of a truncate's writes, each in turn: a
 * truncate that fails leaves the file as it was, and one that succeeds has
 * the new size at the next mount too.
 */
static void
scenario_truncate_pinned(void)
{
	unsigned place;
	int met;

	met = 1;
	for (place = 0; met && place < CUT_FAULTS; place++)
		met = truncate_pinned_at(place);
	CHECK(!met);
	CHECK(place > 1U);
}

/* One truncate whose journal refuses the pinned write of the given place. */
static int
truncate_pinned_at(
	unsigned place)
{
	struct inode *file;
	int error;
	int met;

	volume_mount(0);
	file = repattern();
	pinned_left = (int)place;
	error = vm_resize_truncate(file, CUT_SIZE);
	met = pinned_left < 0;
	pinned_left = -1;
	printf("write %u refused: the truncate answered %d\n", place, error);
	if (error != 0)
		check_cut("after the truncate", file, 4096, 4096U);
	if (error == 0)
		check_cut("after the truncate", file, CUT_SIZE, CUT_SIZE);
	inode_release(file);
	unmount_ends();

	volume_mount(0);
	if (error != 0)
		check_grown("after the next mount", 4096U);
	if (error == 0)
		check_grown("after the next mount", CUT_SIZE);
	return met;
}

/*
 * A volume with the tail journal whose disk fails at each write or flush of a
 * truncate in turn.  A failure that passes leaves a failed truncate's file as
 * it was.  One that stays leaves what the journal took for the next mount to
 * finish: the old size or the new one, and nothing else.
 */
static void
scenario_truncate_tail(void)
{
	unsigned place;
	int for_good;
	int met;

	for (for_good = 0; for_good <= 1; for_good++) {
		met = 1;
		for (place = 0; met && place < CUT_FAULTS; place++)
			met = truncate_tail_at(place, for_good);
		CHECK(!met);
		CHECK(place > 1U);
	}
}

/* One truncate whose disk fails from the given write or flush on, or at it alone. */
static int
truncate_tail_at(
	unsigned place,
	int for_good)
{
	struct inode *file;
	off_t size;
	int error;
	int met;

	volume_mount(0);
	file = repattern();
	if (for_good)
		writes_left = (int)place;
	if (!for_good) {
		fail_once = EIO;
		fail_after = (int)place;
	}
	error = vm_resize_truncate(file, CUT_SIZE);
	met = for_good ? write_error != 0 : fail_after < 0;
	fail_after = -1;
	disk_works();
	printf("%s at %u: the truncate answered %d\n", for_good ? "stopped" : "failed once", place, error);
	inode_release(file);
	unmount_ends();

	/* Restarts the machine: a disk whose flush failed refuses writable mounts until then. */
	disk_restarts();

	/* What the next mount finds is the old file or the new one, whole. */
	volume_mount(0);
	file = find_file("file");
	size = file->i_size;
	inode_release(file);
	printf("the next mount finds the size %lld\n", (long long)size);
	if (error == 0)
		CHECK(size == CUT_SIZE);
	if (error != 0 && !for_good)
		CHECK(size == 4096);
	CHECK(size == CUT_SIZE || size == 4096);
	check_grown("after the next mount", size == CUT_SIZE ? CUT_SIZE : 4096U);
	return met;
}

/*
 * A volume that writes through meets the refusal as an allocation records the
 * new size: it fails, and the file has the size it had.  Every write of the
 * allocation is refused in turn.
 */
static void
scenario_allocate_through(void)
{
	unsigned place;
	int met;

	met = 1;
	for (place = 0; met && place < CUT_FAULTS; place++)
		met = allocate_through_at(place);
	CHECK(!met);
	CHECK(place > 1U);
}

/*
 * One allocation of less than a block past the end of a file of one block,
 * whose disk refuses the write or flush of the given place, once.
 */
static int
allocate_through_at(
	unsigned place)
{
	struct inode_data_extent extent;
	struct inode *file;
	off_t wanted;
	int error;
	int met;

	volume_mount(0);
	file = repattern();
	ANSWER(vm_resize_truncate(file, 8192), 0);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);

	volume_mount(MOUNT_WRITE_THROUGH);
	file = find_file("file");
	fail_once = EIO;
	fail_after = (int)place;
	error = vm_resize_data_map(file, 8192, 4096, INODE_DATA_ALLOCATE, NULL, &extent);
	met = fail_after < 0;
	fail_after = -1;
	disk_works();
	printf("write %u refused: the allocation answered %d\n", place, error);
	wanted = error == 0 ? 12288 : 8192;
	CHECK(file->i_size == wanted);
	inode_release(file);
	unmount_ends();

	volume_mount(0);
	file = find_file("file");
	printf("the next mount finds the size %lld\n", (long long)file->i_size);
	CHECK(file->i_size == wanted);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	return met;
}

/*
 * Gives the volume's file, made on the first use, a first block of the pattern
 * again, on the disk, and returns it referenced.
 */
static struct inode *
repattern(void)
{
	static uint8_t data[4096];
	struct componentname component;
	struct inode *found;
	struct file file;
	int error;

	component.cn_nameptr = "file";
	component.cn_namelen = 4;
	component.cn_flags = 0;
	error = inode_lookup(volume->m_root, &component, &found);
	if (error != 0)
		CHECK(make_file("file", &found) == 0);
	ANSWER(found->i_op->truncate(found, 0), 0);
	kern_memset(&file, 0, sizeof(file));
	file.f_inode = found;
	file.f_ops = found->i_fop;
	kern_memset(data, CUT_PATTERN, sizeof(data));
	CHECK(file.f_ops->pwrite(&file, data, sizeof(data), 0) == (ssize_t)sizeof(data));
	ANSWER(mount_sync_all(), 0);
	return found;
}

/*
 * Grows the file of the mounted volume, checks that it holds pattern bytes of
 * the pattern and zeroes after them, and unmounts.
 */
static void
check_grown(
	const char *what,
	size_t pattern)
{
	struct inode *file;

	file = find_file("file");
	ANSWER(vm_resize_truncate(file, GROWN_SIZE), 0);
	check_cut(what, file, GROWN_SIZE, pattern);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/* The journal's write into the cache, which a scenario may have refused once. */
int
__wrap_buf_write_pinned(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data,
	uint64_t pin)
{
	int error;

	if (pinned_left == 0) {
		pinned_left = -1;
		return ENOMEM;
	}
	if (pinned_left > 0)
		pinned_left--;
	error = __real_buf_write_pinned(disk, block, count, data, pin);
	if (error == 0 && evict_after_pinned == 0) {
		evict_after_pinned = -1;
		evictions++;
		(void)buf_reclaim((size_t)1U << 30, 0);
		read_nomem_after = 0;
	} else if (error == 0 && evict_after_pinned > 0) {
		evict_after_pinned--;
	}
	return error;
}

/* A volume mounted read-only has nothing to lose, whatever its disk's flush says. */
static void
scenario_readonly(void)
{
	volume_mount(MOUNT_READ_ONLY);
	flush_error = EIO;
	ANSWER(mount_sync_all(), 0);
	ANSWER(fsync_inode(volume->m_root), 0);
	flush_error = EOPNOTSUPP;
	ANSWER(mount_sync_all(), 0);
	flush_error = EROFS;
	ANSWER(mount_sync_all(), 0);
	ANSWER(fsync_inode(volume->m_root), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/* A disk that fails and does not refuse is asked again, and says so each time. */
static void
scenario_failing(void)
{
	unsigned try;

	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	flush_error = EIO;
	for (try = 0; try < TEST_TRIES; try++)
		ANSWER(mount_sync_all(), EIO);
	ANSWER(unmount("/vol", 0), EIO);

	/* It works again within the retries, and nothing was given up. */
	disk_works();
	make_directory("kept");
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	CHECK(have_directory("kept"));
}

/*
 * A sync under way while another sync hears of a stop fails as well: what
 * was lost may have been a change made before it.
 */
static void
scenario_two_syncs(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("mine");
	in_pages = other_sync;
	ANSWER(mount_sync_all(), EIO);
	CHECK(in_pages == NULL);
	ANSWER(mount_sync_all(), 0);
}

/* A disk marked read-only while the volume is mounted does not keep it mounted. */
static void
scenario_readonly_later(void)
{
	readonly_later(0);
}

/* The same without a journal. */
static void
scenario_readonly_later_plain(void)
{
	readonly_later(MOUNT_NO_JOURNAL);
}

/* A disk whose writes are refused while its flushes work does not keep the volume mounted. */
static void
scenario_writes_refused(void)
{
	writes_refused(0);
}

/* The same without a journal. */
static void
scenario_writes_refused_plain(void)
{
	writes_refused(MOUNT_NO_JOURNAL);
}

/* The same on a volume that writes through. */
static void
scenario_writes_refused_through(void)
{
	writes_refused(MOUNT_WRITE_THROUGH);
}

/* A sync that runs while the stop is being logged does not report success for what was lost. */
static void
scenario_in_log(void)
{
	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	write_error = EROFS;
	sync_in_log = 1;
	ANSWER(mount_sync_all(), EIO);
	CHECK(sync_in_log == 0);
	ANSWER(mount_sync_all(), 0);
}

/* The log of a read-only mount does not say that the volume stopped, and names the disk's error. */
static void
scenario_readonly_log(void)
{
	volume_mount(MOUNT_READ_ONLY);
	flush_error = EROFS;
	ANSWER(mount_sync_all(), 0);
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 0U);
	CHECK(stopped_syncs_said == 0U);
	CHECK(readonly_syncs_said == 1U);
	CHECK(readonly_error_said == EROFS);
}

/* A volume that stops says so once. */
static void
scenario_stop_said(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	flush_error = EIO;
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 1U);
}

/* A volume whose medium went stops, says so in the log all the same, and is told of by the sync. */
static void
scenario_stop_gone(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	disk_media_revoke(volume_disk);
	hook(hook_argument);
	ANSWER(mount_sync_all(), EIO);
	CHECK(stops_said == 1U);
}

/*
 * A volume that stopped and whose journal was discarded: the page cache may
 * not read the maps of its files any more (EIO), and may neither write to it
 * nor allocate on it, which a volume that takes no write says first (EROFS).
 */
static void
scenario_discarded(void)
{
	struct inode_data_extent extent;
	struct inode *file;

	volume_mount(0);
	CHECK(make_file("file", &file) == 0);
	ANSWER(mount_sync_all(), 0);

	/* The disk refuses the writes of a new directory, and the volume stops. */
	make_directory("lost");
	write_error = EROFS;
	ANSWER(mount_sync_all(), EIO);
	disk_works();
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_READ, NULL, &extent), 0);
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_WRITEBACK, NULL, &extent), EROFS);
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_ALLOCATE, NULL, &extent), EROFS);
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_ALLOCATE_WRITEBACK, NULL, &extent), EROFS);

	/* A kind of mapping nothing knows is refused as ever. */
	ANSWER(file->i_op->data_map(file, 0, 8192, 4U, NULL, &extent), EOPNOTSUPP);

	/* The stop's transactions are discarded, as the first step of an unmount does. */
	ANSWER(volume->m_type->prepare_unmount(volume), 0);
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_READ, NULL, &extent), EIO);
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_WRITEBACK, NULL, &extent), EROFS);
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_ALLOCATE, NULL, &extent), EROFS);
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_ALLOCATE_WRITEBACK, NULL, &extent), EROFS);
	inode_release(file);
}

/* Loses a directory to the flusher's commit, then syncs while the other sync is under way. */
static void
other_sync(void)
{
	lose_directory();
	ANSWER(mount_sync_all(), EIO);
}

/* Marks the disk read-only after a sync, and unmounts. */
static void
readonly_later(
	int flags)
{
	volume_mount(flags);
	ANSWER(mount_sync_all(), 0);
	volume_disk->d_flags |= DISK_READ_ONLY;
	unmount_within(3U);
}

/* Refuses every write after a sync, and unmounts. */
static void
writes_refused(
	int flags)
{
	volume_mount(flags);
	ANSWER(mount_sync_all(), 0);
	write_error = EROFS;
	unmount_within(3U);
}

/* Unmounts, which ends within the tries; each try that fails answers EIO. */
static void
unmount_within(
	unsigned tries)
{
	unsigned try;
	int error;

	error = EIO;
	for (try = 0; try < tries && error != 0; try++) {
		error = unmount("/vol", 0);
		printf("unmount %u answered %d\n", try + 1U, error);
		CHECK(error == 0 || error == EIO);
	}
	CHECK(error == 0);
}

/*
 * Finds the disk anew, as after a restart: the cache keeps nothing of it,
 * and nothing says that it lost writes.
 */
static void
disk_restarts(void)
{
	struct disk *leaf;

	leaf = volume_disk;
	while (leaf->d_parent != NULL)
		leaf = leaf->d_parent;
	ANSWER(buf_invalidate_disk(leaf, BUF_INVALIDATE_DISCARD), 0);
	leaf->d_flush_lost = 0;
	leaf->d_flush_covered = 0;
}

/* Tells whether a failed flush lost writes of the disk. */
static int
disk_lost(void)
{
	struct disk *leaf;

	leaf = volume_disk;
	while (leaf->d_parent != NULL)
		leaf = leaf->d_parent;
	return leaf->d_flush_lost != 0;
}

/* Mounts the volume on /vol. */
static void
volume_mount(
	int flags)
{
	struct fat_mount_args args;
	struct path directory;

	kern_memset(&args, 0, sizeof(args));
	args.fspec = partition_shift != 0 ? "sda1" : "sda";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	ANSWER(mount_at("ufs", &directory, "vol", flags, &args, &volume), 0);
	path_release(&directory);
}

/*
 * Unmounts a volume whose stop a sync already told.  An fsync that failed
 * after it is told once more, and nothing holds the unmount after that.
 */
static void
unmount_ends(void)
{
	int error;

	error = unmount("/vol", 0);
	printf("the unmount answered %d\n", error);
	if (error != 0)
		ANSWER(unmount("/vol", 0), 0);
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

/* Makes a file long enough to need an indirect block. */
static int
make_file(
	const char *name,
	struct inode **result)
{
	static uint8_t data[4096];
	struct inode_creation_request request;
	struct componentname component;
	struct file file;
	off_t offset;
	ssize_t count;
	int error;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	error = inode_create(volume->m_root, &component, &request, result);
	if (error != 0)
		return error;

	/* Writes past what the inode's own pointers reach. */
	kern_memset(&file, 0, sizeof(file));
	file.f_inode = *result;
	file.f_ops = (*result)->i_fop;
	for (offset = 0; offset < 1024 * 1024; offset += (off_t)sizeof(data)) {
		count = file.f_ops->pwrite(&file, data, sizeof(data), offset);
		if (count != (ssize_t)sizeof(data))
			return EIO;
	}
	return 0;
}

/* Makes a file whose first block holds a pattern, and has it on the disk. */
static void
make_patterned(
	struct inode **result)
{
	static uint8_t data[4096];
	struct file file;

	CHECK(make_file("file", result) == 0);
	kern_memset(&file, 0, sizeof(file));
	file.f_inode = *result;
	file.f_ops = (*result)->i_fop;
	kern_memset(data, CUT_PATTERN, sizeof(data));
	CHECK(file.f_ops->pwrite(&file, data, sizeof(data), 0) == (ssize_t)sizeof(data));
	ANSWER(mount_sync_all(), 0);
}

/*
 * Checks that a file has size, begins with pattern bytes of the pattern and
 * reads zeroes from there on, as far as GROWN_SIZE.
 */
static void
check_cut(
	const char *what,
	struct inode *file,
	off_t size,
	size_t pattern)
{
	static uint8_t data[GROWN_SIZE];
	struct file open_file;
	ssize_t expected;
	size_t n;
	uint8_t byte;

	printf("%s: the size is %lld\n", what, (long long)file->i_size);
	CHECK(file->i_size == size);
	expected = GROWN_SIZE;
	if (size < (off_t)GROWN_SIZE)
		expected = (ssize_t)size;
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	kern_memset(data, 0x3c, sizeof(data));
	CHECK(open_file.f_ops->pread(&open_file, data, sizeof(data), 0) == expected);
	for (n = 0; n < (size_t)expected; n++) {
		byte = 0;
		if (n < pattern)
			byte = CUT_PATTERN;
		CHECK(data[n] == byte);
	}
}

/* The file of a name in the volume's root, referenced. */
static struct inode *
find_file(
	const char *name)
{
	struct componentname component;
	struct inode *found;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_lookup(volume->m_root, &component, &found) == 0);
	return found;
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
	printf("the fsync answered %d\n", error);
	return error;
}

/* Makes a directory whose commit, by the flusher, fails; the disk works after that. */
static void
lose_directory(void)
{
	make_directory("lost");
	write_error = EIO;
	hook(hook_argument);
	disk_works();
}

/* Makes a directory whose writes fail after some that land. */
static void
fail_directory(
	int landing)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;
	int error;

	writes_left = landing;
	component.cn_nameptr = "lost";
	component.cn_namelen = 4;
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_DIR, 0755, 0, 0, 0, &request) == 0);
	made = NULL;
	error = inode_mkdir(volume->m_root, &component, &request, &made);
	printf("the mkdir answered %d\n", error);
	if (made != NULL)
		inode_release(made);
	CHECK(error != 0);
}

/* Stops the volume by a change that fails half way; the disk writes again after that, but does not flush. */
static void
stop_volume(void)
{
	fail_directory(1);
	disk_works();
	flush_error = EIO;
}

/* Lets the disk work again. */
static void
disk_works(void)
{
	flush_error = 0;
	write_error = 0;
	refuse_after_flush = 0;
	refused = 0;
	writes_left = -1;
}

/* Lets the disk and memory allocations work again. */
static void
memory_back(void)
{
	disk_works();
	line_refuse = 0;
	heap_refuse = 0;
	nomem_left = 0;
	nomem_after = -1;
	malloc_fail = 0;
	malloc_after = -1;
	read_nomem_after = -1;
	each_request = NULL;
}

/* Notes what a read-ahead asks for, and takes it as queued. */
uint32_t
__wrap_buf_prefetch(
	struct disk *disk,
	uint64_t block,
	uint32_t count)
{
	CHECK(disk->d_block_size == TEST_SECTOR);
	prefetch_block[prefetches] = block;
	prefetch_count[prefetches] = count;
	if (prefetches < 63U)
		prefetches++;
	return count;
}

/*
 * Makes a file of blocks allocated past the end whose data writes have not
 * reached the disk, and fills those blocks on the disk image with a non-zero
 * pattern before any data write or seal zeroes reach them.
 */
static struct inode *
make_unwritten(
	const char *name,
	uint64_t bytes)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode_data_extent extent;
	struct inode *file;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	CHECK(inode_create(volume->m_root, &component, &request, &file) == 0);

	/*
	 * The file grows run by run, as the page cache allocates it.  A run
	 * of one block is zeroed by the allocator, so only the longer runs
	 * remain unwritten until their data or the seal's zeroes land.
	 */
	unwritten_extents = 0;
	while ((uint64_t)file->i_size < bytes) {
		ANSWER(file->i_op->data_map(file, file->i_size, bytes - (uint64_t)file->i_size,
		    INODE_DATA_ALLOCATE, NULL, &extent), 0);
		CHECK(extent.kind == INODE_DATA_NEW);
		if (extent.length <= 8192U)
			continue;
		CHECK(unwritten_extents < 8U);
		unwritten_extent[unwritten_extents++] = extent;
		kern_memset(image + extent.sector * TEST_SECTOR, 'o', (size_t)extent.length);
	}
	CHECK(unwritten_extents != 0 && unwritten_extent[0].offset == 0);
	return file;
}

/*
 * Reads a file's bytes and checks them: zeroes everywhere, except 'w' for
 * the data_length bytes starting at data.
 */
static void
check_bytes(
	struct inode *file,
	off_t offset,
	size_t length,
	off_t data,
	size_t data_length)
{
	static uint8_t buffer[262144];
	struct file open_file;
	uint8_t wanted;
	size_t n;
	off_t at;

	CHECK(length <= sizeof(buffer));
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	kern_memset(buffer, 'x', length);
	CHECK(open_file.f_ops->pread(&open_file, buffer, length, offset) == (ssize_t)length);
	for (n = 0; n < length; n++) {
		at = offset + (off_t)n;
		wanted = 0;
		if (data_length != 0 && at >= data && at < data + (off_t)data_length)
			wanted = 'w';
		if (buffer[n] != wanted) {
			printf("byte %lld is %02x, not %02x\n", (long long)at, buffer[n], wanted);
			CHECK(buffer[n] == wanted);
		}
	}
}

/* Newly allocated blocks nothing has written read as zeroes and map as holes. */
static void
scenario_unwritten_read(void)
{
	struct inode_data_extent extent;
	struct inode *file;
	off_t size;

	volume_mount(0);
	file = make_unwritten("file", 65536);
	size = file->i_size;

	/* Reads and read maps see zeroes without reading the pre-filled disk bytes. */
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_READ, NULL, &extent), 0);
	CHECK(extent.kind == INODE_DATA_HOLE);
	check_bytes(file, 0, (size_t)size, 0, 0);
	check_bytes(file, 10, 100, 0, 0);

	/* After the commit seals zeroes onto disk, read maps report mapped blocks of zeroes. */
	ANSWER(mount_sync_all(), 0);
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_READ, NULL, &extent), 0);
	CHECK(extent.kind == INODE_DATA_MAPPED);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	file = find_file("file");
	check_bytes(file, 0, (size_t)size, 0, 0);
	inode_release(file);
}

/* A partial write into a block nothing has written leaves the surrounding bytes zero. */
static void
scenario_unwritten_write(void)
{
	static uint8_t data[100];
	struct inode *file;
	struct file open_file;
	off_t size;

	volume_mount(0);
	file = make_unwritten("file", 65536);
	size = file->i_size;

	kern_memset(data, 'w', sizeof(data));
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	CHECK(open_file.f_ops->pwrite(&open_file, data, sizeof(data), 10) == (ssize_t)sizeof(data));
	check_bytes(file, 0, (size_t)size, 10, sizeof(data));
	ANSWER(mount_sync_all(), 0);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	file = find_file("file");
	check_bytes(file, 0, (size_t)size, 10, sizeof(data));
	inode_release(file);
}

/* A shrink that stops inside an unwritten block clears it without reading disk bytes. */
static void
scenario_unwritten_truncate(void)
{
	static uint8_t held[8192];
	uint64_t block;
	uint32_t blocks;
	struct inode *file;
	uint32_t per_sector;
	off_t size;

	volume_mount(0);
	file = make_unwritten("file", 65536);
	size = file->i_size;

	ANSWER(vm_resize_truncate(file, 5000), 0);
	ANSWER(vm_resize_truncate(file, size), 0);
	check_bytes(file, 0, (size_t)size, 0, 0);
	ANSWER(mount_sync_all(), 0);
	inode_release(file);

	/* The same where a pinned cache line covers the tail block. */
	file = make_unwritten("held", 65536);
	CHECK(unwritten_extents != 0U && unwritten_extent[0].offset == 0);
	per_sector = volume_disk->d_block_size / TEST_SECTOR;
	block = unwritten_extent[0].sector / per_sector;
	blocks = (uint32_t)(sizeof(held) / volume_disk->d_block_size);
	kern_memcpy(held, image + unwritten_extent[0].sector * TEST_SECTOR, sizeof(held));
	ANSWER(buf_write_pinned(volume_disk, block, blocks, held, HELD_PIN), 0);
	ANSWER(vm_resize_truncate(file, 5000), 0);
	ANSWER(buf_unpin(volume_disk, block, blocks, HELD_PIN, NULL), 0);
	ANSWER(vm_resize_truncate(file, size), 0);
	check_bytes(file, 0, (size_t)size, 0, 0);
	ANSWER(mount_sync_all(), 0);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	file = find_file("file");
	check_bytes(file, 0, (size_t)size, 0, 0);
	inode_release(file);
	file = find_file("held");
	check_bytes(file, 0, (size_t)size, 0, 0);
	inode_release(file);
}

/* A file whose inode left the cache still reads unwritten blocks as zeroes when reloaded. */
static void
scenario_unwritten_reload(void)
{
	struct inode *file;
	off_t size;

	volume_mount(0);
	file = make_unwritten("file", 65536);
	size = file->i_size;
	inode_release(file);
	inode_cache_purge_mount(volume);

	file = find_file("file");
	check_bytes(file, 0, (size_t)size, 0, 0);
	check_bytes(file, 10, 100, 0, 0);
	inode_release(file);
}

/*
 * A new file at the inode number of an unlinked unwritten file, reloaded from
 * disk, reads its own written bytes.
 */
static void
scenario_unwritten_reused(void)
{
	struct componentname component;
	static uint8_t data[100];
	struct inode *file;
	struct file open_file;
	ino_t number;

	volume_mount(0);
	file = make_unwritten("gone", 65536);
	number = file->i_ino;
	component.cn_nameptr = "gone";
	component.cn_namelen = 4;
	component.cn_flags = 0;
	ANSWER(inode_unlink(volume->m_root, &component), 0);
	inode_release(file);
	inode_cache_purge_mount(volume);
	worker_pass();

	CHECK(make_file("new", &file) == 0);
	CHECK(file->i_ino == number);
	kern_memset(data, 'w', sizeof(data));
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	CHECK(open_file.f_ops->pwrite(&open_file, data, sizeof(data), 10) == (ssize_t)sizeof(data));
	inode_release(file);
	inode_cache_purge_mount(volume);

	file = find_file("new");
	check_bytes(file, 0, 65536, 10, sizeof(data));
	inode_release(file);
}

/* The journal lock is taken on reads only while unwritten runs exist in the journal. */
static void
scenario_unwritten_fast(void)
{
	struct inode *unwritten;
	struct inode *written;
	unsigned before;

	volume_mount(0);
	CHECK(make_file("written", &written) == 0);
	ANSWER(mount_sync_all(), 0);

	/* Without any unwritten runs, reads take no journal lock. */
	before = journal_lock_takes;
	check_bytes(written, 10, 100, 0, 0);
	CHECK(journal_lock_takes == before);

	/* While unwritten runs exist, reads check the ordered tables under the journal lock. */
	unwritten = make_unwritten("unwritten", 65536);
	before = journal_lock_takes;
	check_bytes(unwritten, 10, 100, 0, 0);
	CHECK(journal_lock_takes != before);

	/* Once the commit seals those runs, reads take no journal lock again. */
	ANSWER(mount_sync_all(), 0);
	before = journal_lock_takes;
	check_bytes(unwritten, 10, 100, 0, 0);
	CHECK(journal_lock_takes == before);
	before = journal_lock_takes;
	check_bytes(written, 10, 100, 0, 0);
	CHECK(journal_lock_takes == before);
	inode_release(unwritten);
	inode_release(written);
}

/* A file read sequentially asks ahead for no block that nothing has written. */
static void
scenario_unwritten_readahead(void)
{
	struct inode *file;
	uint64_t first;
	uint64_t end;
	off_t offset;
	unsigned run;
	unsigned n;

	volume_mount(0);
	file = make_unwritten("file", 2U * 1024U * 1024U);
	CHECK((file->i_size % 4096) == 0);
	prefetches = 0;
	for (offset = 0; offset < file->i_size; offset += 4096)
		check_bytes(file, offset, 4096, 0, 0);
	CHECK(prefetches < 63U);
	for (n = 0; n < prefetches; n++) {
		for (run = 0; run < unwritten_extents; run++) {
			first = unwritten_extent[run].sector;
			end = first + unwritten_extent[run].length / TEST_SECTOR;
			CHECK(prefetch_block[n] + prefetch_count[n] <= first || prefetch_block[n] >= end);
		}
	}

	/* Once sealed, the same reads do ask ahead. */
	ANSWER(mount_sync_all(), 0);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	file = find_file("file");
	prefetches = 0;
	for (offset = 0; offset < file->i_size; offset += 4096)
		check_bytes(file, offset, 4096, 0, 0);
	CHECK(prefetches != 0);
	inode_release(file);
}

/*
 * A commit that cannot write the seal's zeroes keeps unwritten blocks read
 * as zeroes, both from the open inode and after an inode cache reload.
 */
static void
scenario_unwritten_seal_fail(void)
{
	struct inode *file;
	off_t size;

	volume_mount(0);
	file = make_unwritten("file", 65536);
	size = file->i_size;

	/* The commit's writes fail, leaving its runs tracked in the closed table. */
	writes_left = 0;
	CHECK(mount_sync_all() != 0);
	check_bytes(file, 0, (size_t)size, 0, 0);

	/* Reloading the inode from disk still finds the blocks unwritten. */
	inode_release(file);
	inode_cache_purge_mount(volume);
	file = find_file("file");
	check_bytes(file, 0, (size_t)size, 0, 0);
	inode_release(file);
}

/*
 * The cache still holds an unwritten line of an old owner over new blocks no
 * data reached, and the disk cannot take it at first: the commit is made again
 * and zeroes the blocks then, so that the old bytes are never the file's.
 */
static void
scenario_unwritten_zero_busy(void)
{
	static uint8_t old[UNWRITTEN_LINE];
	struct inode *file;
	uint64_t sector;
	uint64_t at;
	size_t bytes;
	off_t size;
	int answer;

	volume_mount(0);
	file = make_unwritten("file", 65536);
	size = file->i_size;
	sector = unwritten_extent[0].sector;
	bytes = (size_t)unwritten_extent[0].length;
	CHECK(sector + bytes / TEST_SECTOR <= TEST_BAD_SECTORS);

	/* The old owner's bytes wait in the cache over the first blocks. */
	kern_memset(old, 'p', sizeof(old));
	ANSWER(disk_sector_transfer(volume_disk, sector, sizeof(old) / TEST_SECTOR, old, 1, 0, NULL), 0);

	/* The disk refuses them once, and the sync goes on or says so. */
	bad_errno = EBUSY;
	bad_sectors[sector] = 2;
	answer = mount_sync_all();
	printf("the sync with a busy disk answered %d\n", answer);
	CHECK(answer == 0 || answer == EBUSY);
	CHECK(bad_sectors[sector] == 0);
	bad_errno = EIO;
	check_bytes(file, 0, (size_t)size, 0, 0);

	/* The next one has every block of the run zeroed on the disk. */
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 0U);
	check_bytes(file, 0, (size_t)size, 0, 0);
	for (at = 0; at < bytes; at++)
		CHECK(image[sector * TEST_SECTOR + at] == 0);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	file = find_file("file");
	check_bytes(file, 0, (size_t)size, 0, 0);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * An unmount whose last commit fails leaves the volume reading nothing: the
 * tables that tracked unwritten blocks went with the journal.
 */
static void
scenario_unwritten_close_fail(void)
{
	static uint8_t data[100];
	struct inode *file;
	struct file open_file;
	int error;

	volume_mount(0);
	file = make_unwritten("file", 65536);
	during_join = change_in_join;
	error = volume->m_type->prepare_unmount(volume);
	printf("the unmount's first step answered %d\n", error);
	CHECK(during_join == NULL);
	CHECK(error != 0);

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	CHECK(open_file.f_ops->pread(&open_file, data, sizeof(data), 0) == -EIO);
	inode_release(file);
}

/*
 * The last commit, of what came while the journal was taken down, gets no
 * memory: the volume is not read, takes no write and is not marked clean.
 */
static void
scenario_unwritten_close_nomem(void)
{
	static uint8_t data[100];
	struct inode *file;
	struct file open_file;
	uint8_t clean;
	int error;

	volume_mount(0);
	file = make_unwritten("file", 65536);
	during_join = change_short_in_join;
	error = volume->m_type->prepare_unmount(volume);
	printf("the unmount's first step answered %d\n", error);
	CHECK(during_join == NULL);
	CHECK(error == ENOMEM);
	memory_back();
	CHECK(stops_said == 1U);

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	CHECK(open_file.f_ops->pread(&open_file, data, sizeof(data), 0) == -EIO);
	inode_release(file);

	/* The next unmount ends, with no clean mark left on the volume. */
	unmount_ends();
	clean = image[SUPERBLOCK_CLEAN];
	CHECK(clean != 1U);
	volume_mount(0);
	file = find_file("file");
	check_bytes(file, 0, 65536, 0, 0);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * A commit that goes on getting no memory for ten minutes stops nothing
 * while the reserve is intact; once memory returns, sync answers 0 and every
 * write made before and during the shortage survives a remount.
 */
static void
scenario_short_long(void)
{
	struct inode *file;
	unsigned n;

	volume_mount(0);
	make_directory("before");
	file = make_pattern("fbefore", 65536);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);

	/* Refuses ordinary cache pages and device flush memory while the reserve stays intact. */
	line_refuse = 1;
	flush_error = ENOMEM;
	make_directory("during");
	file = make_pattern("fduring", 32768);
	inode_release(file);
	for (n = 0; n < 61U; n++) {
		ticks += 10000U;
		CHECK(mount_sync_all() == ENOMEM);
		hook(hook_argument);
		CHECK(stops_said == 0U);
	}
	/* Writes accepted during the shortage stay intact after recovery and remount. */
	printf("short-long: survived 600s, short_said=%u, stops_said=%u\n", short_said, stops_said);
	CHECK(short_said >= 10U && short_said <= 11U);
	CHECK(stops_said == 0U);
	make_directory("later");
	file = make_pattern("flater", 16384);
	inode_release(file);
	memory_back();
	ANSWER(mount_sync_all(), 0);
	CHECK(short_over_said == 1U);
	ANSWER(unmount("/vol", 0), 0);

	volume_mount(0);
	CHECK(have_directory("before"));
	CHECK(have_directory("during"));
	CHECK(have_directory("later"));
	file = find_file("fbefore");
	CHECK(file->i_size == 65536);
	check_pattern(file, 65536);
	inode_release(file);
	file = find_file("fduring");
	CHECK(file->i_size == 32768);
	check_pattern(file, 32768);
	inode_release(file);
	file = find_file("flater");
	CHECK(file->i_size == 16384);
	check_pattern(file, 16384);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	dump_volume();
}

/*
 * Payload stage ENOMEM for ten minutes with the reserve intact: refusing
 * ordinary buffer-cache pages makes j3_slot_write use reserved lines and
 * immediately write them back, where BIO_WRITE returns ENOMEM inside
 * j3_commit_payload().
 */
static void
scenario_short_payload(void)
{
	struct inode *file;
	unsigned n;

	volume_mount(0);
	make_directory("before");
	file = make_pattern("fbefore", 32768);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);

	/* Evicts clean cache lines so the journal slot uses the commit reserve. */
	(void)buf_reclaim((size_t)1U << 30, 0);
	make_directory("during");
	file = make_pattern("fduring", 16384);
	inode_release(file);
	line_refuse = 1;
	write_error = ENOMEM;
	for (n = 0; n < 61U; n++) {
		ticks += 10000U;
		CHECK(mount_sync_all() == ENOMEM);
		hook(hook_argument);
		CHECK(stops_said == 0U);
	}
	printf("payload_short=%u short_said=%u\n", payload_short_said, short_said);
	CHECK(payload_short_said != 0U);
	CHECK(short_said >= 10U && short_said <= 11U);
	CHECK(stops_said == 0U);

	memory_back();
	ANSWER(mount_sync_all(), 0);
	CHECK(short_over_said == 1U);
	ANSWER(unmount("/vol", 0), 0);

	volume_mount(0);
	CHECK(have_directory("before"));
	CHECK(have_directory("during"));
	file = find_file("fbefore");
	check_pattern(file, 32768);
	inode_release(file);
	file = find_file("fduring");
	check_pattern(file, 16384);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	dump_volume();
}

/*
 * Seal stage ENOMEM for ten minutes with the reserve intact: payload enters
 * the cache and closes the transaction, then seal write/flush returns ENOMEM
 * inside j3_finish_commit().
 */
static void
scenario_short_seal(void)
{
	struct inode *file;
	unsigned n;

	volume_mount(0);
	make_directory("before");
	file = make_pattern("fbefore", 32768);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);

	file = make_unwritten("ufile", 65536);
	inode_release(file);
	make_directory("during");
	file = make_pattern("fduring", 16384);
	inode_release(file);
	write_error = ENOMEM;
	for (n = 0; n < 61U; n++) {
		ticks += 10000U;
		CHECK(mount_sync_all() == ENOMEM);
		hook(hook_argument);
		CHECK(stops_said == 0U);
	}
	printf("seal_short=%u short_said=%u\n", seal_short_said, short_said);
	CHECK(seal_short_said != 0U);
	CHECK(short_said >= 10U && short_said <= 11U);
	CHECK(stops_said == 0U);

	memory_back();
	ANSWER(mount_sync_all(), 0);
	CHECK(short_over_said == 1U);
	ANSWER(unmount("/vol", 0), 0);

	volume_mount(0);
	CHECK(have_directory("before"));
	CHECK(have_directory("during"));
	file = find_file("fbefore");
	check_pattern(file, 32768);
	inode_release(file);
	file = find_file("fduring");
	check_pattern(file, 16384);
	inode_release(file);
	file = find_file("ufile");
	check_bytes(file, 0, 65536, 0, 0);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	dump_volume();
}

/* Refuses home writes right after the seal's second durable flush succeeds. */
static void
home_after_seal_flush(
	const struct bio *bio,
	int error)
{
	if (bio->b_op != BIO_FLUSH || error != 0)
		return;
	seal_flushes++;
	if ((seal_flushes & 1U) == 0U)
		write_error = ENOMEM;
}

/*
 * Home stage ENOMEM for ten minutes with the reserve intact: seal succeeds
 * its two flushes, then home write-back returns ENOMEM inside
 * j3_finish_commit() and keeps the transaction closed for retry.
 */
static void
scenario_short_home(void)
{
	struct inode *file;
	unsigned n;

	volume_mount(0);
	make_directory("before");
	file = make_pattern("fbefore", 32768);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);

	make_directory("during");
	file = make_pattern("fduring", 16384);
	inode_release(file);
	seal_flushes = 0;
	each_request = home_after_seal_flush;
	for (n = 0; n < 61U; n++) {
		ticks += 10000U;
		write_error = 0;
		CHECK(mount_sync_all() == ENOMEM);
		write_error = 0;
		hook(hook_argument);
		CHECK(stops_said == 0U);
	}
	printf("home_short=%u short_said=%u\n", home_short_said, short_said);
	CHECK(home_short_said != 0U);
	CHECK(short_said >= 10U && short_said <= 11U);
	CHECK(stops_said == 0U);

	memory_back();
	ANSWER(mount_sync_all(), 0);
	CHECK(short_over_said == 1U);
	ANSWER(unmount("/vol", 0), 0);

	volume_mount(0);
	CHECK(have_directory("before"));
	CHECK(have_directory("during"));
	file = find_file("fbefore");
	check_pattern(file, 32768);
	inode_release(file);
	file = find_file("fduring");
	check_pattern(file, 16384);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	dump_volume();
}

/*
 * A want of memory at any write or allocation of a commit stops nothing;
 * every file survives a remount reading as zeroes.
 */
static void
scenario_short_stages(void)
{
	struct inode *file;
	char name[16];
	unsigned fired;
	unsigned n;

	volume_mount(0);
	fired = 0;
	for (n = 0; n < 40U; n++) {
		number_name(name, 'u', n);
		file = make_unwritten(name, 65536);
		inode_release(file);
		if (n < 20U)
			nomem_after = (int)n;
		else
			malloc_after = (int)(n - 20U);
		(void)mount_sync_all();
		if (n < 20U && nomem_after < 0)
			fired++;
		memory_back();
		ANSWER(mount_sync_all(), 0);
		CHECK(stops_said == 0U);
	}
	printf("%u writes of a sync failed\n", fired);
	CHECK(fired >= 4U);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	for (n = 0; n < 40U; n++) {
		number_name(name, 'u', n);
		file = find_file(name);
		CHECK(file->i_size >= 65536);
		check_bytes(file, 0, 65536, 0, 0);
		inode_release(file);
	}
	ANSWER(unmount("/vol", 0), 0);
}

/* A failure other than a want of memory stops the volume at once, after ENOMEM too. */
static void
scenario_short_then_eio(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("a");
	flush_error = ENOMEM;
	CHECK(mount_sync_all() == ENOMEM);
	ticks += 10000U;
	CHECK(mount_sync_all() == ENOMEM);
	CHECK(stops_said == 0U);
	memory_back();
	write_error = EIO;
	CHECK(mount_sync_all() != 0);
	CHECK(stops_said == 1U);
}

/* The most requests a commit or an unmount of the busy scenarios makes. */
#define BUSY_REQUESTS		200U

/* How many journal waits the busy scenario lets pass before its disk works again. */
#define BUSY_SLEEPS		8U

/* The errors that say that the disk could not take a request now. */
static const int busy_errors[] = { EBUSY, EAGAIN, EINTR, ETIMEDOUT };

/* The lines that say that a commit is tried again, and that one went through. */
static unsigned busy_said;
static unsigned busy_over_said;

/* Counts the lines of the log about a busy disk. */
static void
busy_log(
	const char *line)
{
	if (strstr(line, "the commit is tried again") != NULL)
		busy_said++;
	if (strstr(line, "after the disk could not take one") != NULL)
		busy_over_said++;
}

/*
 * Syncs a volume, its disk answering one request, by its number, with an
 * error that passes.  Returns whether the sync made that many requests.
 */
static int
busy_stage(
	const uint8_t *base,
	uint8_t *cut,
	int error,
	unsigned place)
{
	struct inode *file;
	int answer;
	int hit;
	int lost;

	/* The volume as it was, with new changes to commit. */
	disk_restarts();
	kern_memcpy(image, base, image_bytes);
	stops_said = 0;
	volume_mount(0);
	file = make_unwritten("unwritten", 65536);
	inode_release(file);
	file = make_pattern("during", 16384);
	inode_release(file);
	make_directory("made");

	/* The sync meets the failure, and the power goes. */
	fail_once = error;
	fail_after = (int)place;
	answer = mount_sync_all();
	hit = fail_after < 0;
	fail_after = -1;
	lost = disk_lost();
	if (!lost)
		CHECK(stops_said == 0U);
	kern_memcpy(cut, image, image_bytes);

	/* Without a loss the next sync writes everything, and the volume goes on. */
	if (lost) {
		CHECK(error == ETIMEDOUT);
		(void)mount_sync_all();
		CHECK(stops_said == 1U);
		CHECK(try_mkdir("after") == EROFS);
		unmount_ends();
	} else {
		if (answer == 0)
			ANSWER(mount_sync_all(), 0);
		else
			(void)mount_sync_all();
		ANSWER(mount_sync_all(), 0);
		CHECK(stops_said == 0U);
		make_directory("after");
		ANSWER(unmount("/vol", 0), 0);
		volume_mount(0);
		CHECK(have_directory("made"));
		CHECK(have_directory("after"));
		file = find_file("during");
		check_pattern(file, 16384);
		inode_release(file);
		file = find_file("unwritten");
		check_bytes(file, 0, 65536, 0, 0);
		inode_release(file);
		ANSWER(unmount("/vol", 0), 0);
	}

	/* What the cut left still has what was synced before, and what this sync said it wrote. */
	disk_restarts();
	kern_memcpy(image, cut, image_bytes);
	volume_mount(0);
	CHECK(have_directory("before"));
	file = find_file("kept");
	check_pattern(file, 65536);
	inode_release(file);
	if (answer == 0)
		CHECK(have_directory("made"));
	ANSWER(unmount("/vol", 0), 0);

	return hit;
}

/*
 * Every request of a commit answers once that the disk cannot take it now:
 * the commit is made again, and nothing stops unless a flush was lost.
 */
static void
scenario_busy_stages(void)
{
	struct inode *file;
	uint8_t *base;
	uint8_t *cut;
	unsigned each;
	unsigned k;
	int hit;

	/* The volume every try starts from. */
	volume_mount(0);
	make_directory("before");
	file = make_pattern("kept", 65536);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	base = malloc(image_bytes);
	cut = malloc(image_bytes);
	CHECK(base != NULL);
	CHECK(cut != NULL);
	kern_memcpy(base, image, image_bytes);

	/* Fails each request of the sync in turn, with each error. */
	for (each = 0; each < sizeof(busy_errors) / sizeof(busy_errors[0]); each++) {
		for (k = 0; k < BUSY_REQUESTS; k++) {
			hit = busy_stage(base, cut, busy_errors[each], k);
			if (!hit)
				break;
		}
		printf("busy-stages: error %d: %u requests failed in turn\n", busy_errors[each], k);
		CHECK(k >= 6U);
		CHECK(k < BUSY_REQUESTS);
	}
	free(base);
	free(cut);
	dump_volume();
}

/* A disk that stays busy or late is given three tries, five seconds apart. */
static void
scenario_busy_gives_up(void)
{
	char name[16];
	uint64_t start;
	unsigned each;
	unsigned n;

	for (each = 0; each < sizeof(busy_errors) / sizeof(busy_errors[0]); each++) {
		volume_mount(0);
		ANSWER(mount_sync_all(), 0);
		number_name(name, 'd', each);
		make_directory(name);
		stops_said = 0;
		write_error = busy_errors[each];

		/* Tries in a burst are one, and the third counted one stops the volume. */
		start = ticks;
		for (n = 0; n < 40U && stops_said == 0U; n++) {
			CHECK(mount_sync_all() != 0);
			ticks += 1000U;
		}
		printf("busy-gives-up: error %d: stopped after %llu ms, %u syncs\n",
		       busy_errors[each], (unsigned long long)(ticks - start), n);
		CHECK(stops_said == 1U);
		CHECK(ticks - start >= 10000U && ticks - start <= 14000U);
		CHECK(try_mkdir("after") == EROFS);
		disk_works();
		busy_ends();
	}
}

/* Ends the mount of a stopped volume, and finds the disk anew. */
static void
busy_ends(void)
{
	unmount_ends();
	disk_restarts();
}

/* A commit that goes through between the failures starts the tries over, and is said once. */
static void
scenario_busy_recovers(void)
{
	char name[16];
	unsigned round;

	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	during_log = busy_log;
	for (round = 0; round < 3U; round++) {
		number_name(name, 'r', round);
		make_directory(name);
		write_error = EBUSY;
		ANSWER(mount_sync_all(), EBUSY);
		ticks += 6000U;
		ANSWER(mount_sync_all(), EBUSY);
		ticks += 6000U;
		write_error = 0;
		ANSWER(mount_sync_all(), 0);
		CHECK(busy_said == round + 1U);
		CHECK(busy_over_said == round + 1U);
	}
	during_log = NULL;
	CHECK(stops_said == 0U);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	for (round = 0; round < 3U; round++) {
		number_name(name, 'r', round);
		CHECK(have_directory(name));
	}
	ANSWER(unmount("/vol", 0), 0);
	dump_volume();
}

/* Lets the disk work again once a begin has waited a while. */
static void
busy_passes(void)
{
	if (journal_sleeps >= BUSY_SLEEPS)
		flush_error = 0;
}

/* Changes files until a begin had to wait for room, and returns what the last change answered. */
static int
fill_until_slept(void)
{
	static uint8_t value[8000];
	struct inode *file;
	char name[16];
	unsigned pass;
	unsigned n;
	int error;

	for (pass = 0; pass < 64U; pass++) {
		kern_memset(value, (int)('a' + pass % 26U), sizeof(value));
		for (n = 0; n < spread_count; n++) {
			number_name(name, 's', n);
			file = find_file(name);
			error = file->i_op->setxattr(file, "user.fill", value, sizeof(value), 0);
			inode_release(file);
			if (error != 0 || journal_sleeps != 0U)
				return error;
		}
	}
	CHECK(!"the transaction never filled");
	return 0;
}

/* A begin that needs a commit for room waits a busy disk out, and goes on. */
static void
scenario_busy_begin(void)
{
	uint64_t start;

	volume_mount(0);
	make_spread();
	sleeps_move_clock = 1;
	journal_sleeps = 0;
	in_journal_sleep = busy_passes;
	flush_error = EBUSY;
	start = ticks;
	ANSWER(fill_until_slept(), 0);
	printf("busy-begin: %u waits, %llu ms\n", journal_sleeps, (unsigned long long)(ticks - start));
	CHECK(journal_sleeps >= BUSY_SLEEPS);
	CHECK(stops_said == 0U);
	in_journal_sleep = NULL;
	make_directory("after");
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	CHECK(have_directory("after"));
	ANSWER(unmount("/vol", 0), 0);
	dump_volume();
}

/* A begin whose disk stays busy waits for the last try, and is refused as on any stopped volume. */
static void
scenario_busy_begin_stop(void)
{
	uint64_t start;
	uint64_t waited;

	volume_mount(0);
	make_spread();
	sleeps_move_clock = 1;
	journal_sleeps = 0;
	flush_error = EBUSY;
	start = ticks;
	ANSWER(fill_until_slept(), EROFS);
	waited = ticks - start;
	printf("busy-begin-stop: %llu ms, %u flushes\n", (unsigned long long)waited, flushes);
	CHECK(waited >= 10000U && waited <= 16000U);
	CHECK(stops_said == 1U);
}

/*
 * Unmounts a changed volume, its disk answering one request, by its number,
 * with an error that passes.  Returns whether the unmount made that many.
 */
static int
busy_unmount_at(
	const uint8_t *base,
	int error,
	unsigned place)
{
	struct inode *file;
	int answer;
	int hit;

	/* The volume as it was, with a change. */
	disk_restarts();
	kern_memcpy(image, base, image_bytes);
	stops_said = 0;
	volume_mount(0);
	make_directory("made");

	/* The unmount meets the failure, and can be made again. */
	fail_once = error;
	fail_after = (int)place;
	answer = unmount("/vol", 0);
	hit = fail_after < 0;
	fail_after = -1;
	if (answer != 0) {
		CHECK(answer == error);
		ANSWER(unmount("/vol", 0), 0);
	}
	if (stops_said != 0U)
		printf("busy-unmount: request %u stopped the volume: %s\n", place, stop_reason_said);
	CHECK(stops_said == 0U);

	/* The next mount has everything. */
	disk_restarts();
	volume_mount(0);
	CHECK(have_directory("before"));
	CHECK(have_directory("made"));
	file = find_file("kept");
	check_pattern(file, 65536);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);

	return hit;
}

/* Every request of an unmount answers once that the disk is busy. */
static void
scenario_busy_unmount(void)
{
	struct inode *file;
	uint8_t *base;
	unsigned each;
	unsigned k;
	int hit;

	volume_mount(0);
	make_directory("before");
	file = make_pattern("kept", 65536);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	base = malloc(image_bytes);
	CHECK(base != NULL);
	kern_memcpy(base, image, image_bytes);
	for (each = 0; each < 3U; each++) {
		for (k = 0; k < BUSY_REQUESTS; k++) {
			hit = busy_unmount_at(base, busy_errors[each], k);
			if (!hit)
				break;
		}
		printf("busy-unmount: error %d: %u requests failed in turn\n", busy_errors[each], k);
		CHECK(k >= 6U);
		CHECK(k < BUSY_REQUESTS);
	}
	free(base);
	dump_volume();
}

/* A begin waits out the want of memory for two seconds, trying a commit ever less often. */
static void
scenario_short_retry_gap(void)
{
	unsigned before;
	uint64_t start;

	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	fill_transaction();
	before = flushes;
	start = ticks;
	CHECK(try_mkdir("over") == ENOMEM);
	printf("waited %llu ms, %u flushes\n", (unsigned long long)(ticks - start), flushes - before);
	CHECK(ticks - start >= 2000U && ticks - start <= 2600U);
	CHECK(flushes - before >= 4U && flushes - before <= 12U);
	CHECK(stops_said == 0U);
}

/* A page write-back's allocation does not wait for memory; a write's waits two seconds. */
static void
scenario_short_writeback(void)
{
	struct inode_data_extent extent;
	struct inode *file;
	uint64_t start;
	uint64_t at;
	unsigned sleeps;
	int error;

	volume_mount(0);
	CHECK(make_file("holed", &file) == 0);
	ANSWER(file->i_op->truncate(file, 4 * 1024 * 1024), 0);
	ANSWER(mount_sync_all(), 0);
	fill_transaction();

	error = 0;
	for (at = 1024U * 1024U; at < 4U * 1024U * 1024U && error == 0; at += 65536U) {
		sleeps = journal_sleeps;
		start = ticks;
		error = file->i_op->data_map(file, (off_t)at, 8192, INODE_DATA_ALLOCATE_WRITEBACK, NULL, &extent);
		CHECK(journal_sleeps == sleeps);
		CHECK(ticks - start < 100U);
	}
	CHECK(error == ENOMEM);
	start = ticks;
	ANSWER(file->i_op->data_map(file, (off_t)at, 8192, INODE_DATA_ALLOCATE, NULL, &extent), ENOMEM);
	printf("the write's allocation waited %llu ms\n", (unsigned long long)(ticks - start));
	CHECK(ticks - start >= 2000U && ticks - start <= 2600U);
	CHECK(stops_said == 0U);
	memory_back();
	ANSWER(mount_sync_all(), 0);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/* A truncate waits ten seconds for memory; a killed thread's waits no longer. */
static void
scenario_short_truncate(void)
{
	truncate_short(0);
}

static void
scenario_short_truncate_kill(void)
{
	truncate_short(1);
}

/*
 * The steps of one truncate share its ten seconds: a commit passes after six
 * seconds of step 1's wait (settling the target size), the transaction is
 * refilled, and step 2 stops once the shared ten-second budget runs out.
 */
static void
scenario_short_truncate_total(void)
{
	struct inode *file;
	uint64_t start;
	uint64_t elapsed;
	int error;

	volume_mount(0);
	spread_count = 1024U;
	make_spread();
	file = make_pattern("big", 128U * 1024U * 1024U);
	ANSWER(mount_sync_all(), 0);
	fill_transaction();
	passes = 0;
	refills = 0;
	refill_ticks = 0;
	when_through = short_again;
	pass_at = ticks + 6000U;
	in_journal_sleep = memory_at_times;
	watched_lock = &file->i_lock;
	after_operation = refill;
	start = ticks;
	error = vm_resize_truncate(file, 0);
	elapsed = ticks - start;
	printf("waited %llu ms (refill %llu ms), error %d, %u commits passed, %u refills, size %lld\n",
	    (unsigned long long)elapsed, (unsigned long long)refill_ticks, error, passes, refills,
	    (long long)file->i_size);
	CHECK(refills >= 1U);
	CHECK(passes == 1U);
	CHECK(elapsed >= refill_ticks);
	CHECK(elapsed - refill_ticks >= 9500U && elapsed - refill_ticks <= 16000U);
	CHECK(error == 0 && file->i_size == 0);
	CHECK(stops_said == 0U);
	after_operation = NULL;
	watched_lock = NULL;
	in_journal_sleep = NULL;
	when_through = NULL;
	sleeps_move_clock = 0;
	memory_back();
	ANSWER(mount_sync_all(), 0);
	inode_release(file);
}

/* Behind a truncate that waits, a create waits two seconds and a write-back not at all. */
static void
scenario_short_queue(void)
{
	struct inode *file;
	uint64_t start;

	volume_mount(0);
	CHECK(make_file("holed", &holed) == 0);
	ANSWER(holed->i_op->truncate(holed, 4 * 1024 * 1024), 0);
	file = make_pattern("file", 1024U * 1024U);
	ANSWER(mount_sync_all(), 0);
	fill_transaction();
	queued_tried = 0;
	in_journal_sleep = queue_behind;
	start = ticks;
	CHECK(file->i_op->truncate(file, 0) == ENOMEM);
	printf("the truncate waited %llu ms\n", (unsigned long long)(ticks - start));
	CHECK(queued_tried == 1);
	CHECK(ticks - start >= 10000U && ticks - start <= 12000U);
	CHECK(stops_said == 0U);
	memory_back();
	ANSWER(mount_sync_all(), 0);
	inode_release(file);
	inode_release(holed);
}

/* An unlink that waits for the worker's queue gives up when the worker gets no memory. */
static void
scenario_short_backpressure(void)
{
	struct componentname component;
	struct inode *file;
	char name[16];
	uint64_t start;
	unsigned n;

	volume_mount(0);
	for (n = 0; n <= 1025U; n++) {
		number_name(name, 'e', n);
		file = make_empty(name);
		inode_release(file);
	}
	ANSWER(mount_sync_all(), 0);
	for (n = 0; n < 1024U; n++) {
		number_name(name, 'e', n);
		unlink_file(name, 0);
	}
	ANSWER(mount_sync_all(), 0);
	sleeps_move_clock = 1;

	/* The worker gets no memory for a read while it reclaims the first inode. */
	ANSWER(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1), 0);
	read_nomem_after = 1;
	worker_pass();
	read_nomem_after = -1;

	number_name(name, 'e', 1024U);
	start = ticks;
	unlink_file(name, ENOMEM);
	printf("the unlink waited %llu ms\n", (unsigned long long)(ticks - start));
	CHECK(ticks - start >= 10000U && ticks - start <= 12000U);
	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	ANSWER(inode_lookup(volume->m_root, &component, &file), 0);
	CHECK(file->i_linkcount == 1);
	inode_release(file);

	fatal_pending = 1;
	start = ticks;
	unlink_file(name, ENOMEM);
	CHECK(ticks - start < 100U);
	fatal_pending = 0;
	CHECK(stops_said == 0U);
}

/*
 * An unmount gives up on a reclaim worker that stays short of memory and
 * leaves the volume writing; once memory is back it ends.
 */
static void
scenario_short_unmount(void)
{
	struct inode *file;
	uint64_t start;

	volume_mount(0);
	file = make_empty("gone");
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	unlink_file("gone", 0);
	ANSWER(mount_sync_all(), 0);
	sleeps_move_clock = 1;
	ANSWER(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1), 0);
	read_nomem_after = 1;
	worker_pass();
	read_nomem_after = -1;

	start = ticks;
	ANSWER(unmount("/vol", 0), ENOMEM);
	printf("the unmount waited %llu ms\n", (unsigned long long)(ticks - start));
	CHECK(ticks - start >= 10000U && ticks - start <= 12000U);
	CHECK(stops_said == 0U);
	file = make_pattern("later", 65536);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	worker_pass();
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	file = find_file("later");
	check_pattern(file, 65536);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * Each write and flush of an unmount fails in turn.  Before the journal is
 * taken down the unmount is refused and the volume writes on (except a
 * non-ENOMEM header failure); after, the volume stops.  Either way the next
 * mount finds what was written.
 */
static void
scenario_short_close_replay(void)
{
	static const int errors[2] = { ENOMEM, EIO };
	struct inode *file;
	char old[16];
	char later[16];
	unsigned refused_before;
	unsigned refused_after;
	unsigned losses;
	unsigned stops;
	unsigned late;
	unsigned n;
	unsigned k;
	int wrote;
	int error;
	int hit;
	int lost;

	refused_before = 0;
	refused_after = 0;
	losses = 0;
	for (n = 0; n < 4U; n++) {
		late = n / 2U;
		for (k = 0; k < 100U; k++) {
			volume_mount(0);
			number_name(old, 'o', n * 100U + k);
			number_name(later, 'n', n * 100U + k);
			file = make_pattern(old, 65536);
			inode_release(file);
			ANSWER(mount_sync_all(), 0);
			stops = stops_said;
			if (late != 0U)
				during_join = change_in_join_once;
			fail_once = errors[n % 2U];
			fail_after = (int)k;
			error = unmount("/vol", 0);
			hit = fail_after < 0;
			fail_after = -1;
			during_join = NULL;
			lost = disk_lost();
			if (error == 0 && !lost) {
				CHECK(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1) == 0);
				volume_mount(0);
			}

			/* What a volume that writes on takes is kept. */
			wrote = 0;
			if (lost) {
				losses++;
			} else if (stops_said == stops) {
				file = make_pattern(later, 65536);
				inode_release(file);
				ANSWER(mount_sync_all(), 0);
				wrote = 1;
				if (error != 0)
					refused_before++;
			} else if (error != 0) {
				refused_after++;
			}
			if (error != 0 || !lost)
				unmount_ends();
			if (lost) {
				ANSWER(volume_mount_error("ufs", "vol", 0), EROFS);
				disk_restarts();
			}
			CHECK(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1) == 0);
			volume_mount(0);
			file = find_file(old);
			check_pattern(file, 65536);
			inode_release(file);

			/* What came while the journal was taken down is committed. */
			if (late != 0U && error == 0) {
				file = find_file(late_name);
				inode_release(file);
			}
			if (wrote) {
				file = find_file(later);
				check_pattern(file, 65536);
				inode_release(file);
			}
			ANSWER(unmount("/vol", 0), 0);

			if (!hit)
				break;
		}
		printf("error %d, late %u: the unmount makes %u writes and flushes\n",
		    errors[n % 2U], late, k);
		CHECK(k < 100U);
	}
	printf("refused before=%u after=%u\n", refused_before, refused_after);
	CHECK(refused_before != 0U);
	CHECK(refused_after != 0U);
	CHECK(losses != 0U);
}

/* Shutdown preparation ends while commits get no memory and stops nothing. */
static void
scenario_short_shutdown(void)
{
	uint64_t start;

	volume_mount(0);
	fill_transaction();
	start = ticks;
	ANSWER(system_shutdown_prepare(), ENOMEM);
	printf("the preparation took %llu ms\n", (unsigned long long)(ticks - start));
	CHECK(ticks - start < 60000U);
	CHECK(stops_said == 0U);
	memory_back();
	ANSWER(system_shutdown_prepare(), 0);
}

/* An append that gets no memory is not answered with success. */
static void
scenario_short_append(void)
{
	CHECK(write_short("append", "big", 4096, 4096, 1000) == -ENOMEM);
}

/*
 * A write that crosses into what needs the journal answers only what reached
 * the file and grows the file only by that.
 */
static void
scenario_short_append_cross(void)
{
	(void)write_short("cross", "big1", 4096, 4096, 12288);
	(void)write_short("uneven", "big2", 5000, 4096 + 904, 12288);
	CHECK(write_short("overlap", "big3", 9000, 100, 20000) == 8092);
}

/* A write whose read of the inode's block gets no memory is not a success. */
static void
scenario_short_append_read(void)
{
	write_read_short('r', 4096, 4096, 1000, 0);
	write_read_short('s', 9000, 8500, 1000, 0);
	write_read_short('t', 4096, 4096, 1000, 1);
	write_read_short('u', 9000, 8500, 1000, 1);
}

/*
 * A failed allocation of the page cache leaves the file's size as it was, on
 * the disk too.
 */
static void
scenario_short_allocate_size(void)
{
	pmem_too = 1;
	allocate_short('a', 0, 0, 1000);
	allocate_short('b', 0, 1, 65536);
	allocate_short('c', 1, 0, 65536);
	allocate_short('d', 1, 1, 65536);
	pmem_too = 0;
}

/*
 * A map of a page reads the block pointers past the cache when memory is
 * refused, one level or two, without waiting, and reads the same blocks; so
 * it does for pointers no commit has taken yet.
 */
static void
scenario_short_map(void)
{
	static const off_t places[3] = { 16384, 4 << 20, 400 << 20 };
	struct inode_data_extent extent;
	struct inode *file;
	uint64_t wanted[3];
	uint64_t sector;
	unsigned committed;
	unsigned n;

	volume_mount(0);
	file = make_empty("file");
	ANSWER(file->i_op->truncate(file, 512LL << 20), 0);
	for (n = 0; n < 3; n++)
		ANSWER(file->i_op->data_map(file, places[n], 65536, INODE_DATA_ALLOCATE, NULL, &extent), 0);

	/* Maps each place before the commit and after it, with the cache emptied of what it may drop. */
	for (committed = 0; committed < 2; committed++) {
		for (n = 0; n < 3; n++) {
			ANSWER(map_page(file, places[n], 0, &wanted[n]), 0);
			CHECK(wanted[n] != 0);
			ANSWER(map_page(file, places[n], 1, &sector), 0);
			CHECK(sector == wanted[n]);
			CHECK(memory_waits == 0);

			/* Each level of pointers is looked for a few times, not for ever. */
			CHECK(map_refusals <= n * MAP_LEVEL_REFUSALS);
		}
		ANSWER(mount_sync_all(), 0);
	}
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/* The same on a partition: the lines belong to the disk under it. */
static void
scenario_short_map_partition(void)
{
	scenario_short_map();
}

/* What look_while_writing() maps, how often it did and how often it still does. */
static struct inode *look_file;
static uint64_t look_wanted[2];
static unsigned looks;
static unsigned looks_left;
static off_t look_shift;

/* Maps both places by the read map in the middle of a commit, with memory refused. */
static void
look_while_writing(void)
{
	static const off_t places[2] = { 4 << 20, 400 << 20 };
	struct inode_data_extent extent;
	unsigned n;
	int error;

	for (n = 0; n < learned_tables; n++) {
		if (learned_table[n] < request_block + request_blocks && request_block < learned_table[n] + 8U) {
			printf("the home of a table is written\n");
			return;
		}
	}
	looks++;
	(void)buf_reclaim((size_t)1 << 30, 0);
	in_reclaim_wait = count_wait;
	memory_waits = 0;
	memory_back_after = 0;
	for (n = 0; n < 2; n++) {
		kern_memset(&extent, 0, sizeof(extent));
		line_refuse = 1;
		error = look_file->i_op->data_map(look_file, places[n] + look_shift, 4096, INODE_DATA_READ, NULL, &extent);
		line_refuse = 0;
		CHECK(error == 0);
		CHECK(extent.kind == INODE_DATA_MAPPED || extent.kind == INODE_DATA_HOLE);
		CHECK(extent.kind != INODE_DATA_MAPPED || extent.sector == look_wanted[n]);
		printf("look %u place %u kind %d sector %llu waits %u reads %u\n", looks, n, (int)extent.kind, (unsigned long long)extent.sector, memory_waits, read_requests);
		CHECK(memory_waits == 0);
	}
	in_reclaim_wait = NULL;
	if (--looks_left != 0)
		during_write = look_while_writing;
}

/* Before every write of the commit and of the homes. */
static void
scenario_short_map_committing(void)
{
	static const off_t places[2] = { 4 << 20, 400 << 20 };
	struct inode_data_extent extent;
	uint64_t sector;
	unsigned round;
	unsigned n;

	volume_mount(0);
	look_file = make_empty("file");
	ANSWER(look_file->i_op->truncate(look_file, 512LL << 20), 0);
	for (round = 0; round < 3; round++) {
		for (n = 0; n < 2; n++) {
			ANSWER(look_file->i_op->data_map(look_file, places[n] + round * 65536, 65536, INODE_DATA_ALLOCATE, NULL, &extent), 0);
			look_wanted[n] = extent.sector;
			look_shift = (off_t)round * 65536;
		}
		looks_left = 1000;
		if (round != 0)
			during_write = look_while_writing;
		ANSWER(mount_sync_all(), 0);
		ANSWER(mount_sync_all(), 0);
		during_write = NULL;
		if (round == 0) {
			learn_reads = 1;
			for (n = 0; n < 2; n++)
				ANSWER(map_page(look_file, places[n], 1, &sector), 0);
			learn_reads = 0;
			CHECK(learned_tables == 3);
		}
	}
	CHECK(looks > 6);
	inode_release(look_file);
	ANSWER(unmount("/vol", 0), 0);
}

/* A pointer block the disk cannot read is an error, not a hole. */
static void
scenario_map_read_error(void)
{
	static const off_t places[2] = { 4 << 20, 400 << 20 };
	struct inode_data_extent extent;
	struct inode *file;
	uint64_t wanted;
	uint64_t sector;
	unsigned n;

	volume_mount(0);
	file = make_empty("file");
	ANSWER(file->i_op->truncate(file, 512LL << 20), 0);
	for (n = 0; n < 2; n++)
		ANSWER(file->i_op->data_map(file, places[n], 65536, INODE_DATA_ALLOCATE, NULL, &extent), 0);
	ANSWER(mount_sync_all(), 0);
	ANSWER(mount_sync_all(), 0);
	for (n = 0; n < 2; n++) {
		ANSWER(map_page(file, places[n], 0, &wanted), 0);
		CHECK(wanted != 0);
		read_error = EIO;
		ANSWER(map_page(file, places[n], 1, &sector), EIO);
		CHECK(memory_waits == 0);
		read_error = 0;
		ANSWER(map_page(file, places[n], 1, &sector), 0);
		CHECK(sector == wanted);
	}
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/* The heap refused too: a map has no memo and still ends. */
static void
scenario_short_map_no_heap(void)
{
	static const off_t places[2] = { 4 << 20, 400 << 20 };
	struct inode_data_extent extent;
	struct inode *file;
	uint64_t wanted;
	uint64_t sector;
	unsigned n;

	volume_mount(0);
	file = make_empty("file");
	ANSWER(file->i_op->truncate(file, 512LL << 20), 0);
	for (n = 0; n < 2; n++)
		ANSWER(file->i_op->data_map(file, places[n], 65536, INODE_DATA_ALLOCATE, NULL, &extent), 0);
	ANSWER(mount_sync_all(), 0);
	ANSWER(mount_sync_all(), 0);
	for (n = 0; n < 2; n++) {
		ANSWER(map_page(file, places[n], 0, &wanted), 0);
		heap_refuse = 1;
		read_requests = 0;
		ANSWER(map_page(file, places[n], 1, &sector), 0);
		heap_refuse = 0;
		printf("reads %u\n", read_requests);
		CHECK(sector == wanted);
		CHECK(memory_waits == 0);
	}
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/* A write past the direct blocks inside an operation takes a reserved line for the pointers it reads. */
static void
scenario_map_reserve(void)
{
	struct buf_reserve_use outer;
	struct buf_reserve *own;
	struct inode_data_extent extent;
	struct inode *file;
	uint64_t wanted;
	uint64_t sector;

	volume_mount(0);
	file = make_empty("file");
	ANSWER(file->i_op->truncate(file, 512LL << 20), 0);
	ANSWER(file->i_op->data_map(file, 4 << 20, 65536, INODE_DATA_ALLOCATE, NULL, &extent), 0);
	ANSWER(mount_sync_all(), 0);
	ANSWER(mount_sync_all(), 0);
	ANSWER(map_page(file, 4 << 20, 0, &wanted), 0);
	CHECK(buf_reserve_open(volume_disk, 4, 0, &own) == 0);
	buf_reserve_enter(&outer, own, BUF_RESERVE_OPERATION);
	ANSWER(map_page(file, 4 << 20, 1, &sector), 0);
	CHECK(sector == wanted);
	printf("taken %u\n", outer.taken);
	CHECK(outer.taken != 0);
	buf_reserve_leave(&outer);
	buf_reserve_close(own);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/* A volume with no way past the cache waits for the line of the pointers. */
static void
scenario_short_map_plain(void)
{
	struct inode_data_extent extent;
	struct inode *file;
	uint64_t wanted;
	uint64_t sector;

	volume_mount(MOUNT_NO_JOURNAL);
	file = make_empty("file");
	ANSWER(file->i_op->truncate(file, 8LL << 20), 0);
	ANSWER(file->i_op->data_map(file, 4 << 20, 65536, INODE_DATA_ALLOCATE, NULL, &extent), 0);
	ANSWER(mount_sync_all(), 0);
	ANSWER(map_page(file, 4 << 20, 0, &wanted), 0);

	/* The memory comes back while it waits, and it goes on. */
	memory_back_after = 3;
	ANSWER(map_page(file, 4 << 20, 1, &sector), 0);
	CHECK(sector == wanted);
	CHECK(memory_waits == 3);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * A volume whose disk is a file of a volume without a journal.  The map of
 * the one above waits for no line of its own disk, while the read of the file
 * under it has no way past the cache and waits for its own.
 */
static void
scenario_short_map_loop(void)
{
	static uint8_t data[65536];
	struct inode_data_extent extent;
	struct fat_mount_args args;
	struct file lower;
	struct path directory;
	struct disk *stacked;
	struct mount *below;
	struct inode *file;
	uint64_t wanted;
	uint64_t sector;
	size_t offset;
	size_t bytes;
	ssize_t count;
	int fd;

	/* Copies the image STACKED names into a file of the volume. */
	bytes = 32U * 1024U * 1024U;
	CHECK(image_bytes > 2U * bytes);
	fd = open(getenv("STACKED"), 0);
	CHECK(fd >= 0);
	volume_mount(MOUNT_NO_JOURNAL);
	below = volume;
	stacked_file = make_empty("image");
	kern_memset(&lower, 0, sizeof(lower));
	lower.f_inode = stacked_file;
	lower.f_ops = stacked_file->i_fop;
	for (offset = 0; offset < bytes; offset += sizeof(data)) {
		count = read(fd, data, sizeof(data));
		CHECK(count == (ssize_t)sizeof(data));
		CHECK(lower.f_ops->pwrite(&lower, data, sizeof(data), (off_t)offset) == (ssize_t)sizeof(data));
	}
	(void)close(fd);
	ANSWER(mount_sync_all(), 0);

	/* Makes the disk of the file and mounts it. */
	stacked = disk_alloc();
	CHECK(stacked != NULL);
	kern_strcpy(stacked->d_name, "loop0");
	stacked->d_block_size = TEST_SECTOR;
	stacked->d_block_count = bytes / TEST_SECTOR;
	stacked->d_max_transfer_blocks = 128;
	stacked->d_ops = &stacked_ops;
	CHECK(disk_create(stacked) == 0);
	kern_memset(&args, 0, sizeof(args));
	args.fspec = "loop0";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	ANSWER(mount_at("ufs", &directory, "above", 0, &args, &volume), 0);
	path_release(&directory);

	/* A file above whose page is reached by a block of pointers. */
	file = make_empty("file");
	ANSWER(file->i_op->truncate(file, 8LL << 20), 0);
	ANSWER(file->i_op->data_map(file, 4 << 20, 65536, INODE_DATA_ALLOCATE, NULL, &extent), 0);
	ANSWER(mount_sync_all(), 0);

	/* A second sync writes what the first left dirty in the file below, so that every line can go. */
	ANSWER(mount_sync_all(), 0);
	ANSWER(map_page(file, 4 << 20, 0, &wanted), 0);

	/* The memory comes back while the file below waits for a line. */
	memory_back_after = 3;
	ANSWER(map_page(file, 4 << 20, 1, &sector), 0);
	CHECK(sector == wanted);
	CHECK(memory_waits == 3);

	/* The one above goes first. */
	inode_release(file);
	ANSWER(unmount("/above", 0), 0);
	volume = below;
	inode_release(stacked_file);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * A last commit of an unmount that fails discards what it did not write:
 * the next mount shows none of it, and the volume checks clean.
 */
static void
scenario_close_fail_remount(void)
{
	struct inode *file;

	volume_mount(0);
	file = make_pattern("kept", 65536);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	during_join = change_in_join;
	ANSWER(unmount("/vol", 0), EIO);
	CHECK(during_join == NULL);
	CHECK(stops_said == 1U);
	write_error = 0;
	unmount_ends();
	check_after_failed_close();
}

/*
 * The same with a line of what is discarded held: the unmount says the
 * volume is busy and keeps it mounted until the line is let go.
 */
static void
scenario_close_fail_busy(void)
{
	struct inode *file;
	uint64_t start;

	volume_mount(0);
	file = make_pattern("kept", 65536);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	during_join = change_in_join_and_hold;
	start = ticks;
	ANSWER(unmount("/vol", 0), EIO);
	CHECK(held_line != NULL);
	CHECK(ticks - start <= kern_ms_to_ticks(2000));
	write_error = 0;

	/* The stop has been said, and the line is still held. */
	start = ticks;
	ANSWER(unmount("/vol", 0), EBUSY);
	ANSWER(unmount("/vol", 0), EBUSY);
	CHECK(ticks - start <= kern_ms_to_ticks(4000));
	buf_release(held_line);
	held_line = NULL;
	ANSWER(unmount("/vol", 0), 0);
	check_after_failed_close();
}

/*
 * A header of the journal that cannot be written, once everything is home,
 * stops the volume, and nothing is lost.
 */
static void
scenario_record_applied_eio(void)
{
	struct inode *file;
	uint32_t header;
	int error;

	volume_mount(0);
	file = make_pattern("kept", 65536);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	make_directory("before");
	header = journal_header_sector();
	bad_sectors[header] = 1;
	error = unmount("/vol", 0);
	bad_sectors[header] = 0;
	CHECK(error == EIO);
	CHECK(stops_said == 1U);
	unmount_ends();
	volume_mount(0);
	CHECK(have_directory("before"));
	file = find_file("kept");
	check_pattern(file, 65536);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	dump_volume();
}

/*
 * A journal whose interval commit cannot be hooked goes away, without a
 * commit, even where the disk refuses writes then: nothing stops.
 */
static void
scenario_open_hook_fail(void)
{
	hook_fail = EAGAIN;
	hook_fail_breaks_writes = 1;
	volume_mount(0);
	CHECK(hook_fail == 0);
	write_error = 0;
	CHECK(stops_said == 0U);
	make_directory("after");
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	CHECK(have_directory("after"));
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * A rename whose removal of the old name fails, with the new one added,
 * takes the new one away; where it cannot, the volume stops.
 */
static void
scenario_rename_undo(void)
{
	static char long_name[231];
	static char name[231];
	struct componentname from;
	struct componentname to;
	struct inode *a;
	struct inode *b;
	struct inode *source;
	struct inode *target;
	uint8_t *saved;
	unsigned stops;
	unsigned stopped;
	unsigned n;
	int reached;
	int error;
	int k;

	/* A directory of two blocks of long names, and the file to move there. */
	volume_mount(0);
	make_directory("a");
	make_directory("b");
	a = find_file("a");
	b = find_file("b");
	source = make_in_directory(a, "src");
	for (n = 0; n < 40U; n++) {
		kern_memset(name, 'q', 230U);
		name[0] = (char)('0' + n / 10U);
		name[1] = (char)('0' + n % 10U);
		from.cn_nameptr = name;
		from.cn_namelen = 230U;
		from.cn_flags = 0;
		CHECK(inode_link(b, &from, source) == 0);
	}
	inode_release(source);
	inode_release(a);
	inode_release(b);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	saved = calloc(1, image_bytes);
	CHECK(saved != NULL);
	kern_memcpy(saved, image, image_bytes);

	kern_memset(long_name, 'z', 230U);
	from.cn_nameptr = "src";
	from.cn_namelen = 3U;
	from.cn_flags = 0;
	to.cn_nameptr = long_name;
	to.cn_namelen = 230U;
	to.cn_flags = 0;
	stopped = 0;
	for (k = 0; k < 64; k++) {
		kern_memcpy(image, saved, image_bytes);
		volume_mount(0);
		a = find_file("a");
		b = find_file("b");
		stops = stops_said;
		evictions = 0;
		evict_after_pinned = k;
		error = inode_rename(a, &from, b, &to, 0);
		reached = evictions != 0;
		evict_after_pinned = -1;
		read_nomem_after = -1;

		/* A volume that goes on has exactly one of the names. */
		if (stops_said == stops) {
			source = lookup_in(a, "src");
			target = lookup_in(b, long_name);
			CHECK((source != NULL) == (error != 0));
			CHECK((target != NULL) == (error == 0));
			if (source != NULL)
				inode_release(source);
			if (target != NULL)
				inode_release(target);
		} else {
			stopped++;
			CHECK(mount_sync_all() != 0);
		}
		inode_release(a);
		inode_release(b);
		unmount_ends();
		CHECK(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1) == 0);
		if (!reached)
			break;
	}
	free(saved);
	printf("%d places, %u stopped the volume\n", k, stopped);
	CHECK(k < 64);
	CHECK(stopped != 0U);
}

/* Writes a name of a letter and a number. */
static void
number_name(
	char *name,
	char letter,
	unsigned number)
{
	unsigned scale;
	unsigned length;

	name[0] = letter;
	length = 1;
	for (scale = 10000U; scale != 0; scale /= 10U) {
		if (number / scale != 0 || scale == 1U || length > 1U)
			name[length++] = (char)('0' + number / scale % 10U);
	}
	name[length] = '\0';
}

/* Tries to make a directory in the volume's root; answers what the kernel said. */
static int
try_mkdir(
	const char *name)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;
	int error;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_DIR, 0755, 0, 0, 0, &request) == 0);
	made = NULL;
	error = inode_mkdir(volume->m_root, &component, &request, &made);
	if (made != NULL)
		inode_release(made);
	return error;
}

/*
 * Fills the running transaction while no commit gets memory: sets an
 * extended attribute on each of the spread files until a begin is refused.
 */
static void
fill_transaction(void)
{
	static uint8_t value[8000];
	struct inode *file;
	char name[16];
	unsigned pass;
	unsigned n;
	int error;

	make_spread();
	sleeps_move_clock = 1;
	flush_error = ENOMEM;
	for (pass = 0; pass < 64U; pass++) {
		kern_memset(value, (int)('a' + pass % 26U), sizeof(value));
		for (n = 0; n < spread_count; n++) {
			number_name(name, 's', n);
			file = find_file(name);
			error = file->i_op->setxattr(file, "user.fill", value, sizeof(value), 0);
			inode_release(file);
			if (error != 0) {
				CHECK(error == ENOMEM);
				return;
			}
		}
	}
	CHECK(!"the transaction never filled");
}

/* Makes, once, files whose attributes and inodes fill the running transaction. */
static void
make_spread(void)
{
	struct inode *file;
	char name[16];
	unsigned n;

	if (spread_made)
		return;
	for (n = 0; n < spread_count; n++) {
		number_name(name, 's', n);
		file = make_empty(name);
		inode_release(file);
	}
	ANSWER(mount_sync_all(), 0);
	spread_made = 1;
}

/* The byte of a deterministic pattern at an offset. */
static uint8_t
pattern_at(
	off_t at)
{
	return (uint8_t)((uint64_t)at / 4096U * 7U + (uint64_t)at % 251U + 1U);
}

/* Makes a file of a length, holding the pattern. */
static struct inode *
make_pattern(
	const char *name,
	uint64_t bytes)
{
	static uint8_t data[4096];
	struct inode *file;
	struct file open_file;
	uint64_t offset;
	unsigned n;

	file = make_empty(name);
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (offset = 0; offset < bytes; offset += sizeof(data)) {
		for (n = 0; n < sizeof(data); n++)
			data[n] = pattern_at((off_t)(offset + n));
		CHECK(open_file.f_ops->pwrite(&open_file, data, sizeof(data), (off_t)offset) == (ssize_t)sizeof(data));
	}
	return file;
}

/* Reads a file up to a length and checks it holds the pattern. */
static void
check_pattern(
	struct inode *file,
	off_t length)
{
	static uint8_t buffer[4096];
	struct file open_file;
	off_t offset;
	size_t amount;
	size_t n;

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (offset = 0; offset < length; offset += (off_t)amount) {
		amount = sizeof(buffer);
		if ((off_t)amount > length - offset)
			amount = (size_t)(length - offset);
		CHECK(open_file.f_ops->pread(&open_file, buffer, amount, offset) == (ssize_t)amount);
		for (n = 0; n < amount; n++)
			CHECK(buffer[n] == pattern_at(offset + (off_t)n));
	}
}

/* Makes an empty file in the volume's root. */
static struct inode *
make_empty(
	const char *name)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *file;
	int error;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	error = inode_create(volume->m_root, &component, &request, &file);
	if (error != 0)
		printf("creating %s: error %d\n", name, error);
	CHECK(error == 0);
	return file;
}

/* Unlinks a file of the volume's root, expecting an answer. */
static void
unlink_file(
	const char *name,
	int wanted)
{
	struct componentname component;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	ANSWER(inode_unlink(volume->m_root, &component), wanted);
}

/*
 * Truncates a file of 1 MiB to nothing while no commit gets memory, by a
 * thread killed already or not, and verifies the bound and intact bytes.
 */
static void
truncate_short(
	int killed)
{
	struct inode *file;
	uint64_t start;
	off_t size;

	volume_mount(0);
	file = make_pattern("file", 1024U * 1024U);
	ANSWER(mount_sync_all(), 0);
	fill_transaction();
	fatal_pending = killed;
	start = ticks;
	CHECK(file->i_op->truncate(file, 0) == ENOMEM);
	size = file->i_size;
	printf("the truncate waited %llu ms; the size is %lld\n",
	    (unsigned long long)(ticks - start), (long long)size);
	if (killed)
		CHECK(ticks - start < 100U);
	else
		CHECK(ticks - start >= 10000U && ticks - start <= 12000U);
	CHECK(size == 1024 * 1024);
	CHECK(stops_said == 0U);
	fatal_pending = 0;
	check_pattern(file, size);
	memory_back();
	ANSWER(mount_sync_all(), 0);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	file = find_file("file");
	CHECK(file->i_size == size);
	check_pattern(file, size);
	ANSWER(file->i_op->truncate(file, 0), 0);
	CHECK(file->i_size == 0);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/* Lets the next commit get memory once some time of waiting has passed. */
static void
memory_at_times(void)
{
	if (ticks >= pass_at) {
		flush_error = 0;
		pass_at = ticks + 6000U;
	}
}

/* Fills the transaction again once a step of the truncate has ended. */
static void
refill(void)
{
	uint64_t rstart;

	rstart = ticks;
	after_operation = NULL;
	in_journal_sleep = NULL;
	when_through = NULL;
	fill_transaction();
	refills++;
	watched_armed = 0;
	pass_at = ticks + 6000U;
	in_journal_sleep = memory_at_times;
	when_through = short_again;
	after_operation = refill;
	refill_ticks += ticks - rstart;
}

/* A commit that went through leaves the next ones short of memory again. */
static void
short_again(void)
{
	passes++;
	flush_error = ENOMEM;
}

/* Another thread's create and page write-back behind the truncate that waits. */
static void
queue_behind(void)
{
	static struct thread other_thread;
	struct inode_data_extent extent;
	uint64_t start;
	int error;

	in_journal_sleep = NULL;
	running = &other_thread;
	start = ticks;
	CHECK(try_mkdir("behind") == ENOMEM);
	printf("the create behind waited %llu ms\n", (unsigned long long)(ticks - start));
	CHECK(ticks - start >= 2000U && ticks - start <= 2600U);
	start = ticks;
	error = holed->i_op->data_map(holed, 2 * 1024 * 1024, 8192, INODE_DATA_ALLOCATE_WRITEBACK, NULL, &extent);
	printf("the write-back behind answered %d after %llu ms\n", error, (unsigned long long)(ticks - start));
	CHECK(error == ENOMEM);
	CHECK(ticks - start < 100U);
	running = &test_thread;
	queued_tried = 1;
}

/* Writes from another thread behind a truncate that waits on a full transaction. */
static void
write_behind(void)
{
	static struct thread other_thread;
	static uint8_t data[32768];
	struct file open_file;

	in_journal_sleep = NULL;
	running = &other_thread;
	CHECK(behind_length <= sizeof(data));
	kern_memset(data, 'A', behind_length);
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = behind_file;
	open_file.f_ops = behind_file->i_fop;
	behind_answer = open_file.f_ops->pwrite(&open_file, data, behind_length, behind_offset);
	printf("the write behind answered %lld, the size is %lld\n", (long long)behind_answer,
	    (long long)behind_file->i_size);
	running = &test_thread;
}

/*
 * Mounts, makes a file of a size and writes into it behind a truncate that
 * gets no memory for its commit.  The answer and the size must agree, on the
 * disk as in memory.
 */
static ssize_t
write_short(
	const char *name,
	const char *big_name,
	uint64_t bytes,
	off_t offset,
	size_t length)
{
	struct inode *file;
	struct inode *big;

	volume_mount(0);
	behind_file = make_bytes(name, bytes);
	big = make_pattern(big_name, 1024U * 1024U);
	ANSWER(mount_sync_all(), 0);
	fill_transaction();
	behind_offset = offset;
	behind_length = length;
	behind_answer = 99999;
	in_journal_sleep = write_behind;
	CHECK(big->i_op->truncate(big, 0) == ENOMEM);
	CHECK(behind_answer != 99999);
	CHECK(behind_answer == -ENOMEM || behind_answer > 0);
	CHECK(stops_said == 0U);
	check_written(behind_file, (off_t)bytes, offset, behind_answer);
	memory_back();
	ANSWER(mount_sync_all(), 0);
	inode_release(big);
	inode_release(behind_file);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	file = find_file(name);
	check_written(file, (off_t)bytes, offset, behind_answer);
	check_grows_zero(file, file->i_size, file->i_size + 20000);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	return behind_answer;
}

/*
 * Writes into a file while, with the cache empty, each read in turn fails
 * once: the answer, the size and the bytes must agree.
 */
static void
write_read_short(
	char letter,
	uint64_t bytes,
	off_t offset,
	size_t length,
	int same_mount)
{
	static uint8_t data[4096];
	struct file open_file;
	struct inode *file;
	char name[16];
	ssize_t answer;
	unsigned refused;
	unsigned k;
	int hit;

	CHECK(length <= sizeof(data));
	refused = 0;
	for (k = 0; k < 100U; k++) {
		volume_mount(0);
		number_name(name, letter, k);
		file = make_bytes(name, bytes);
		ANSWER(mount_sync_all(), 0);
		ANSWER(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1), 0);
		kern_memset(data, 'A', length);
		kern_memset(&open_file, 0, sizeof(open_file));
		open_file.f_inode = file;
		open_file.f_ops = file->i_fop;
		read_once = 1;
		read_nomem_after = (int)k;
		answer = open_file.f_ops->pwrite(&open_file, data, length, offset);
		hit = read_nomem_after < 0;
		read_nomem_after = -1;
		read_once = 0;
		printf("read %u: the write answered %lld, the size is %lld\n", k, (long long)answer,
		    (long long)file->i_size);
		CHECK(answer == -ENOMEM || answer > 0);
		CHECK(stops_said == 0U);
		if (answer < (ssize_t)length)
			refused++;
		check_written(file, (off_t)bytes, offset, answer);
		if (same_mount) {
			struct inode_data_extent extent;
			off_t tail_block;
			size_t tail_within;
			size_t tail_check;
			size_t idx;

			ANSWER(mount_sync_all(), 0);
			tail_block = (file->i_size / 8192) * 8192;
			tail_within = (size_t)(file->i_size - tail_block);
			if (tail_within != 0U && answer < (ssize_t)length) {
				ANSWER(file->i_op->data_map(file, tail_block, 4096, INODE_DATA_READ, NULL, &extent), 0);
				CHECK(extent.kind == INODE_DATA_MAPPED);
				tail_check = 8192U - tail_within;
				for (idx = 0; idx < tail_check; idx++)
					CHECK(image[extent.sector * TEST_SECTOR + tail_within + idx] == 0);
			}
			check_grows_zero(file, file->i_size, file->i_size + 20000);
			ANSWER(mount_sync_all(), 0);
			inode_release(file);
			ANSWER(unmount("/vol", 0), 0);
		} else {
			ANSWER(mount_sync_all(), 0);
			inode_release(file);
			ANSWER(unmount("/vol", 0), 0);
			volume_mount(0);
			file = find_file(name);
			check_written(file, (off_t)bytes, offset, answer);
			check_grows_zero(file, file->i_size, file->i_size + 20000);
			inode_release(file);
			ANSWER(unmount("/vol", 0), 0);
		}
		if (!hit)
			break;
	}
	CHECK(k < 100U);
	CHECK(refused != 0U);
}

/*
 * Allocates a run past a file's end with one read or unpinned cache lines
 * failing at each place in turn: a failure leaves the size as it was.
 */
static void
allocate_short(
	char letter,
	int deep,
	int evict,
	uint64_t length)
{
	static uint8_t block[8192];
	struct inode_data_extent extent;
	struct file open_file;
	struct inode *file;
	char name[16];
	off_t before;
	off_t after;
	unsigned failed;
	unsigned k;
	int error;
	int hit;

	failed = 0;
	for (k = 0; k < 100U; k++) {
		volume_mount(0);
		number_name(name, letter, k);
		if (deep != 0) {
			file = make_empty(name);
			kern_memset(&open_file, 0, sizeof(open_file));
			open_file.f_inode = file;
			open_file.f_ops = file->i_fop;
			CHECK(open_file.f_ops->pwrite(&open_file, block, sizeof(block),
			    (off_t)(12 + 1024 + 5) * 8192) == (ssize_t)sizeof(block));
		} else if (evict != 0) {
			file = make_bytes(name, 12U * 8192U);
		} else {
			file = make_bytes(name, 100000);
		}
		ANSWER(mount_sync_all(), 0);
		ANSWER(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1), 0);
		(void)buf_reclaim((size_t)1U << 30, 0);
		before = file->i_size;
		read_once = 1;
		evictions = 0;
		if (evict != 0)
			evict_after_pinned = (int)k;
		else
			read_nomem_after = (int)k;
		error = file->i_op->data_map(file, before, length, INODE_DATA_ALLOCATE, NULL, &extent);
		hit = evict != 0 ? evictions != 0U : read_nomem_after < 0;
		evict_after_pinned = -1;
		read_nomem_after = -1;
		read_once = 0;
		printf("place %u: the allocation answered %d, the size went from %lld to %lld\n", k, error,
		    (long long)before, (long long)file->i_size);
		CHECK(stops_said == 0U);
		if (error != 0) {
			failed++;
			CHECK(file->i_size == before);
		} else {
			CHECK(file->i_size > before);
		}
		after = file->i_size;
		ANSWER(mount_sync_all(), 0);
		inode_release(file);
		ANSWER(unmount("/vol", 0), 0);
		volume_mount(0);
		file = find_file(name);
		CHECK(file->i_size == after);
		check_grows_zero(file, after, after + 100000);
		inode_release(file);
		ANSWER(unmount("/vol", 0), 0);
		if (!hit)
			break;
	}
	CHECK(k < 100U);
	CHECK(failed != 0U);
}

/* Makes a file of any byte length holding the pattern. */
static struct inode *
make_bytes(
	const char *name,
	uint64_t bytes)
{
	struct inode *file;
	uint64_t rounded;

	rounded = (bytes + 4095U) & ~UINT64_C(4095);
	file = make_pattern(name, rounded);
	if (rounded != bytes)
		ANSWER(vm_resize_truncate(file, (off_t)bytes), 0);
	return file;
}

/* Checks size and contents after a write of 'A' from offset with return value answer. */
static void
check_written(
	struct inode *file,
	off_t old_size,
	off_t offset,
	ssize_t answer)
{
	static uint8_t buffer[4096];
	struct file open_file;
	off_t size;
	off_t at;
	size_t amount;
	size_t n;
	uint8_t wanted;

	size = old_size;
	if (answer > 0 && offset + answer > size)
		size = offset + answer;
	if (file->i_size != size)
		printf("the size is %lld, not %lld\n", (long long)file->i_size, (long long)size);
	CHECK(file->i_size == size);
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (at = 0; at < size; at += (off_t)amount) {
		amount = sizeof(buffer);
		if ((off_t)amount > size - at)
			amount = (size_t)(size - at);
		CHECK(open_file.f_ops->pread(&open_file, buffer, amount, at) == (ssize_t)amount);
		for (n = 0; n < amount; n++) {
			wanted = at + (off_t)n < old_size ? pattern_at(at + (off_t)n) : 0;
			if (answer > 0 && at + (off_t)n >= offset && at + (off_t)n < offset + answer)
				wanted = 'A';
			if (buffer[n] != wanted) {
				printf("byte %lld is %02x, not %02x\n", (long long)(at + (off_t)n), buffer[n], wanted);
				CHECK(buffer[n] == wanted);
			}
		}
	}
}

/* Checks that a file holds only zeroes from one offset to another. */
static void
check_zeroes(
	struct inode *file,
	off_t from,
	off_t to)
{
	static uint8_t buffer[4096];
	struct file open_file;
	off_t at;
	size_t amount;
	size_t n;

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (at = from; at < to; at += (off_t)amount) {
		amount = sizeof(buffer);
		if ((off_t)amount > to - at)
			amount = (size_t)(to - at);
		CHECK(open_file.f_ops->pread(&open_file, buffer, amount, at) == (ssize_t)amount);
		for (n = 0; n < amount; n++) {
			if (buffer[n] != 0) {
				printf("byte %lld is %02x past the end at %lld\n", (long long)(at + (off_t)n),
				    buffer[n], (long long)from);
				CHECK(buffer[n] == 0);
			}
		}
	}
}

/* Grows a file and checks that it holds only zeroes past its old size. */
static void
check_grows_zero(
	struct inode *file,
	off_t from,
	off_t to)
{
	if (to <= from)
		return;
	ANSWER(vm_resize_truncate(file, to), 0);
	check_zeroes(file, from, to);
}

/* A change that comes as the journal goes out of service, whose commit then fails. */
static void
change_in_join(void)
{
	make_directory("late");
	write_error = EIO;
}

/* A change while the journal is taken down, whose commit gets no memory. */
static void
change_short_in_join(void)
{
	make_directory("late");
	flush_error = ENOMEM;
}

/* A change while the journal is taken down, with a unique name each time. */
static void
change_in_join_once(void)
{
	static unsigned made;

	number_name(late_name, 'j', made++);
	make_directory(late_name);
}

/* Changes the volume as change_in_join() does and holds a line the change writes. */
static void
change_in_join_and_hold(void)
{
	change_in_join();
	during_write = hold_root_line;
}

/* Takes the line of the root directory's inode, and keeps it. */
static void
hold_root_line(void)
{
	const uint8_t *super;
	uint64_t inode_table;
	uint32_t shift;

	super = image + SUPERBLOCK_PLACE;
	inode_table = (uint64_t)super[SUPERBLOCK_IBLKNO] | (uint64_t)super[SUPERBLOCK_IBLKNO + 1U] << 8;
	shift = super[SUPERBLOCK_FSBTODB];
	CHECK(buf_get(volume_disk, (inode_table << shift) + 1U, &held_line) == 0);
}

/* The volume after a last commit that failed: none of "late", and all it takes. */
static void
check_after_failed_close(void)
{
	struct inode *file;

	volume_mount(0);
	CHECK(!have_directory("late"));
	file = find_file("kept");
	check_pattern(file, 65536);
	inode_release(file);
	make_directory("after");
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	CHECK(have_directory("after"));
	ANSWER(unmount("/vol", 0), 0);
	dump_volume();
}

/* The sector the journal's header begins at, told by its first bytes. */
static uint32_t
journal_header_sector(void)
{
	size_t sector;

	for (sector = 0; sector < image_bytes / TEST_SECTOR && sector < TEST_BAD_SECTORS; sector++) {
		if (kern_memcmp(image + sector * TEST_SECTOR, "ZUJ3", 4) == 0)
			return (uint32_t)sector;
	}
	CHECK(!"a volume without a journal header");
	return 0;
}

/* Makes a file of a name in a directory. */
static struct inode *
make_in_directory(
	struct inode *directory,
	const char *name)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	CHECK(inode_create(directory, &component, &request, &made) == 0);
	return made;
}

/* Finds a name of a directory, or NULL. */
static struct inode *
lookup_in(
	struct inode *directory,
	const char *name)
{
	struct componentname component;
	struct inode *found;
	int error;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	found = NULL;
	error = inode_lookup(directory, &component, &found);
	CHECK(error == 0 || error == ENOENT);
	return error == 0 ? found : NULL;
}

/* Counts a wait for memory, and gives the memory back when it is time. */
static void
count_wait(void)
{
	memory_waits++;
	if (memory_back_after != 0 && memory_waits == memory_back_after)
		line_refuse = 0;
}

/*
 * Maps one page of a file for a write-back with the cache emptied of what it
 * may drop, memory given or refused, and counts the waits for memory.
 */
static int
map_page(
	struct inode *file,
	off_t offset,
	int refuse,
	uint64_t *sector)
{
	struct inode_data_extent extent;
	struct bufcache_stats before;
	struct bufcache_stats after;
	int error;

	(void)buf_reclaim((size_t)1 << 30, 0);
	buf_get_stats(&before);
	kern_memset(&extent, 0, sizeof(extent));
	in_reclaim_wait = count_wait;
	memory_waits = 0;
	line_refuse = refuse;
	error = file->i_op->data_map(file, offset, 4096, INODE_DATA_WRITEBACK, NULL, &extent);
	line_refuse = 0;
	in_reclaim_wait = NULL;
	buf_get_stats(&after);
	printf("a map at %lld: error %d, %u waits, %llu refusals, sector %llu\n", (long long)offset, error, memory_waits,
	    (unsigned long long)(after.physical_failures - before.physical_failures), (unsigned long long)extent.sector);

	/* Ends the write the map noted, which is not made. */
	if (error == 0 && file->i_op->data_written != NULL)
		file->i_op->data_written(file, &extent, 0);
	*sector = extent.sector;
	map_refusals = after.physical_failures - before.physical_failures;
	return error;
}

/* The disk made of a file: each request is the file's read or write, in the caller's thread. */
static int
stacked_submit(
	struct disk *disk,
	struct bio *bio)
{
	struct file lower;
	ssize_t done;
	size_t bytes;
	off_t at;

	(void)disk;
	if (bio->b_op == BIO_FLUSH) {
		bio_complete(bio, 0, 0);
		return 0;
	}
	CHECK(bio->b_data != NULL);
	kern_memset(&lower, 0, sizeof(lower));
	lower.f_inode = stacked_file;
	lower.f_ops = stacked_file->i_fop;
	bytes = (size_t)bio->b_block_count * TEST_SECTOR;
	at = (off_t)(bio->b_mapped_block * TEST_SECTOR);
	if (bio->b_op == BIO_READ)
		done = lower.f_ops->pread(&lower, bio->b_data, bytes, at);
	else
		done = lower.f_ops->pwrite(&lower, bio->b_data, bytes, at);
	if (done < 0)
		printf("the file below answered %d\n", (int)done);
	bio_complete(bio, done < 0 ? (int)-done : 0, done < 0 ? 0 : (size_t)done);
	return 0;
}

/* Writes the volume, its clean mark taken off, to the file DUMP names for fsck. */
static void
dump_volume(void)
{
	const char *path;
	uint8_t mark;
	int fd;

	path = getenv("DUMP");
	if (path == NULL)
		return;
	mark = image[SUPERBLOCK_CLEAN];
	image[SUPERBLOCK_CLEAN] = 0;
	fd = open(path, 0x241, 0644);
	CHECK(fd >= 0);
	CHECK(write(fd, image, image_bytes) == (long)image_bytes);
	(void)close(fd);
	image[SUPERBLOCK_CLEAN] = mark;
}

/* Runs what a scenario wants to happen before a range is written back, once. */
int
__wrap_buf_writeback_range(
	struct disk *disk,
	uint64_t block,
	uint32_t count)
{
	void (*step)(void);

	step = before_home;
	before_home = NULL;
	if (step != NULL)
		step();
	return __real_buf_writeback_range(disk, block, count);
}

/*
 * The same before a range is unpinned, which answers ENOMEM without doing
 * anything when a scenario asked for that once.
 */
int
__wrap_buf_unpin(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	uint64_t pin,
	unsigned *kept)
{
	void (*step)(void);

	step = before_unpin;
	before_unpin = NULL;
	if (step != NULL)
		step();

	/* Refuses this unpin when asked. */
	if (refuse_unpin) {
		refuse_unpin = 0;
		refused_unpins++;
		return ENOMEM;
	}

	return __real_buf_unpin(disk, block, count, pin, kept);
}

/* Keeps the medium as a flush leaves it. */
static void
keep_medium(void)
{
	if (cut_count == CUT_MEDIA)
		return;
	cut_media[cut_count] = malloc(cut_bytes);
	CHECK(cut_media[cut_count] != NULL);
	kern_memcpy(cut_media[cut_count], medium, cut_bytes);
	cut_count++;
}

/* Changes the mode of one of the home scenarios' files. */
static void
change_mode(
	unsigned which)
{
	struct inode *inode;
	struct stat status;

	inode = find_file(home_file[which]);
	kern_memset(&status, 0, sizeof(status));
	status.st_mode = 0600;
	ANSWER(inode->i_op->setattr(inode, &status, INODE_ATTR_MODE), 0);
	inode_release(inode);
}

/* The mode of one of the home scenarios' files. */
static unsigned
mode_of(
	unsigned which)
{
	struct inode *inode;
	unsigned mode;

	inode = find_file(home_file[which]);
	mode = inode->i_mode & 07777U;
	inode_release(inode);
	return mode;
}

/*
 * The second change, made before the first commit writes its home; the unpin
 * that follows that write answers ENOMEM.
 */
static void
change_second(void)
{
	change_mode(1);
	refuse_unpin = 1;
}

/* The third change, made before the second commit unpins. */
static void
change_third(void)
{
	change_mode(2);
}

/*
 * A commit unpins a line and is about to write it home when another change
 * pins the line again.  The power then goes after each flush of the commit
 * that takes the first one's slot, or (home-next) of the next commit, whose
 * record is then the only one replay applies.  The unpin after that write
 * fails, so the line counts as held.  What the first commit made
 * durable is still there.  The files' inodes share a line when the volume
 * starts inside a page of its disk.
 */
static void
scenario_home_race(void)
{
	struct inode *file;
	uint8_t *start;
	uint64_t line;
	char name[8];
	unsigned found;
	unsigned n;
	unsigned wrong;

	start = image - (size_t)partition_shift * TEST_SECTOR;
	cut_bytes = image_bytes + (size_t)(partition_shift + partition_tail) * TEST_SECTOR;
	volume_mount(0);
	ANSWER(unmount("/vol", 0), 0);
	sleeps_move_clock = 1;
	volume_mount(0);

	/* Three files whose inodes lie in one line of the unaligned volume. */
	line = 0;
	found = 0;
	for (n = 0; n < 90U && found < HOME_FILES; n++) {
		name[0] = 'h';
		name[1] = (char)('0' + n / 10U);
		name[2] = (char)('0' + n % 10U);
		name[3] = '\0';
		file = make_pattern(name, 512);
		if (found == 0 && file->i_ino % 32U == 28U)
			line = file->i_ino;
		if (line != 0 && (file->i_ino == line || file->i_ino == line + 6U || file->i_ino == line + 8U))
			kern_memcpy(home_file[found++], name, sizeof(name));
		inode_release(file);
	}
	CHECK(found == HOME_FILES);
	ANSWER(mount_sync_all(), 0);
	ANSWER(mount_sync_all(), 0);
	CHECK(mode_of(0) == 0644U);
	medium = calloc(1, cut_bytes);
	CHECK(medium != NULL);
	kern_memcpy(medium, start, cut_bytes);
	cache_count = 0;

	/* The first commit, whose line is pinned again before its home is written. */
	change_mode(0);
	before_home = change_second;
	hook(hook_argument);
	CHECK(before_home == NULL);

	if (home_next) {
		/* The next commit: its record is in place before its homes. */
		after_flush = keep_medium;
		hook(hook_argument);
	} else {
		/* The second one finds the line pinned by the third, which takes the first one's slot. */
		before_unpin = change_third;
		hook(hook_argument);
		CHECK(before_unpin == NULL);
		after_flush = keep_medium;
		hook(hook_argument);
	}
	after_flush = NULL;
	CHECK(refused_unpins == 1U);
	CHECK(cut_count != 0);
	unmount_ends();

	wrong = 0;
	for (n = 0; n < cut_count; n++) {
		kern_memcpy(start, cut_media[n], cut_bytes);
		kern_memcpy(medium, cut_media[n], cut_bytes);
		cache_count = 0;
		CHECK(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1) == 0);
		volume_mount(0);
		printf("cut %u: modes %o %o %o\n", n, mode_of(0), mode_of(1), mode_of(2));
		if (mode_of(0) != 0600U || (!home_next && mode_of(1) != 0600U))
			wrong++;
		ANSWER(unmount("/vol", 0), 0);
	}
	CHECK(wrong == 0);
}

/*
 * The block that marks the volume clean cannot be written: the unmount says
 * so once, the unmounts after it end, and what was synced is there.
 */
static void
scenario_clean_mark_fails(void)
{
	clean_mark_fails(0, "kept");
	clean_mark_fails(MOUNT_NO_JOURNAL, "kept too");
}

/* Unmounts a volume mounted with flags whose superblock cannot be written. */
static void
clean_mark_fails(
	uint64_t flags,
	const char *name)
{
	unsigned said;
	int found;

	volume_mount(flags);
	make_directory(name);
	ANSWER(mount_sync_all(), 0);

	/* The first unmount fails and stops the volume; the next say so once at most, and end. */
	said = stops_said;
	bad_sectors[SUPERBLOCK_PLACE / TEST_SECTOR] = 1;
	ANSWER(unmount("/vol", 0), EIO);
	CHECK(stops_said == said + 1U);
	unmount_ends();
	volume = NULL;

	/* The disk works again. */
	bad_sectors[SUPERBLOCK_PLACE / TEST_SECTOR] = 0;
	volume_mount(0);
	found = have_directory(name);
	CHECK(found);
	ANSWER(unmount("/vol", 0), 0);
	volume = NULL;
}

/*
 * An unmount refused by an error that passes, as it marks the volume clean,
 * leaves the volume in use and without the mark; the unmount tried again
 * marks it.
 */
static void
scenario_clean_mark_back(void)
{
	clean_mark_back(0, 0, "a");
	clean_mark_back(0, 1, "b");
	clean_mark_back(MOUNT_NO_JOURNAL, 0, "c");
	clean_mark_back(MOUNT_NO_JOURNAL, 1, "d");
}

/* Has the unmount of a volume mounted with flags refused at the mark, for want of memory or as busy. */
static void
clean_mark_back(
	uint64_t flags,
	int busy,
	const char *name)
{
	unsigned said;

	volume_mount(flags);
	ANSWER(mount_sync_all(), 0);
	said = stops_said;

	/* The mark stays in the cache, for a later sync to write. */
	if (busy) {
		bad_errno = EBUSY;
		bad_sectors[SUPERBLOCK_PLACE / TEST_SECTOR] = 1;
		ANSWER(unmount("/vol", 0), EBUSY);
		bad_sectors[SUPERBLOCK_PLACE / TEST_SECTOR] = 0;
		bad_errno = EIO;
	} else {
		nomem_from = SUPERBLOCK_PLACE / TEST_SECTOR;
		nomem_end = nomem_from + 16U;
		nomem_left = 1;
		ANSWER(unmount("/vol", 0), ENOMEM);
		CHECK(nomem_left == 0);
	}
	CHECK(stops_said == said);

	/* The volume goes on, not marked clean. */
	make_directory(name);
	ANSWER(mount_sync_all(), 0);
	CHECK(image[SUPERBLOCK_CLEAN] != 1U);

	/* The next unmount marks it. */
	ANSWER(unmount("/vol", 0), 0);
	volume = NULL;
	CHECK(image[SUPERBLOCK_CLEAN] == 1U);
}

/*
 * The last extended attribute of a file is removed with nothing in the cache
 * and every read refused for want of memory from the first on, the second on
 * and so on: a removal that fails leaves the attribute, and the volume goes
 * on taking writes.
 */
static void
scenario_xattr_remove_short(void)
{
	static uint8_t value[8000];
	static uint8_t back[8000];
	struct inode *file;
	unsigned refused;
	ssize_t size;
	int allowed;
	int error;

	volume_mount(0);
	file = make_empty("file");
	kern_memset(value, 'x', sizeof(value));
	refused = 0;
	for (allowed = 0; allowed < 12; allowed++) {
		/* The attribute is on the disk, and nothing is in the cache. */
		ANSWER(file->i_op->setxattr(file, "user.big", value, sizeof(value), 0), 0);
		ANSWER(mount_sync_all(), 0);
		ANSWER(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1), 0);

		/* The removal reads no more than the allowed times. */
		read_nomem_after = allowed;
		error = file->i_op->removexattr(file, "user.big");
		read_nomem_after = -1;
		printf("%d reads: the removal answered %d\n", allowed, error);
		CHECK(error == 0 || error == ENOMEM);
		CHECK(stops_said == 0);

		/* A failed one left the attribute as it was. */
		if (error != 0) {
			refused++;
			size = file->i_op->getxattr(file, "user.big", back, sizeof(back));
			CHECK(size == (ssize_t)sizeof(value));
			CHECK(kern_memcmp(value, back, sizeof(value)) == 0);
		}
	}

	/* Some were refused, and the last had all the reads it asked for. */
	CHECK(refused != 0);
	CHECK(error == 0);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	volume = NULL;
}

/*
 * A pinned write over three lines of the cache, two of them in part, gets
 * no memory or no read from the first on, the second on and so on: one that
 * fails leaves no line changed.
 */
static void
scenario_pinned_whole(void)
{
	int allowed;
	int refused;
	int error;

	/* Allocations are refused. */
	refused = 0;
	for (allowed = 0; allowed < 24; allowed++) {
		error = pinned_write_refused(0, allowed);
		if (error != 0)
			refused++;
	}
	CHECK(refused >= 3 && error == 0);

	/* Reads are refused. */
	refused = 0;
	for (allowed = 0; allowed < 4; allowed++) {
		error = pinned_write_refused(1, allowed);
		if (error != 0)
			refused++;
	}
	CHECK(refused == 2 && error == 0);
}

/*
 * Writes blocks 40004 to 40019 pinned with nothing in the cache and, after
 * allowed of them, every allocation or every read refused.  Returns what the
 * write answered.
 */
static int
pinned_write_refused(
	int reads,
	int allowed)
{
	static uint8_t data[16U * TEST_SECTOR];
	unsigned kept;
	int error;

	/* Nothing is in the cache. */
	ANSWER(buf_invalidate_disk(volume_disk, BUF_INVALIDATE_DISCARD), 0);
	(void)buf_reclaim((size_t)1U << 30, 0);
	CHECK(buf_dirty_lines(volume_disk) == 0);

	/* The write, short of memory. */
	kern_memset(data, 0x5a, sizeof(data));
	if (reads) {
		read_nomem_after = allowed;
	} else {
		pmem_too = 1;
		malloc_after = allowed;
	}
	error = buf_write_pinned(volume_disk, 40004, 16, data, 7);
	read_nomem_after = -1;
	malloc_after = -1;
	pmem_too = 0;
	printf("%d %s: the write answered %d, %u lines changed\n",
	    allowed, reads ? "reads" : "allocations", error, (unsigned)buf_dirty_lines(volume_disk));

	/* All of its lines wait for the journal, or none does. */
	if (error != 0) {
		CHECK(error == ENOMEM);
		CHECK(buf_dirty_lines(volume_disk) == 0);
	} else {
		CHECK(buf_dirty_lines(volume_disk) == 3U);
	}

	/* The pin is let go; the bytes are thrown away with the lines. */
	(void)buf_unpin(volume_disk, 40004, 16, 7, &kept);
	return error;
}

/*
 * A mount goes without a commit while a line of the running transaction is
 * in use for five seconds: no line of the transaction stays behind, and none
 * of it reaches the disk.
 */
static void
scenario_drop_busy(void)
{
	uint64_t start;
	size_t place;
	int found;

	volume_mount(0);
	make_directory("kept");
	ANSWER(mount_sync_all(), 0);
	make_directory("dropped");
	CHECK(buf_dirty_lines(volume_disk) != 0);

	/* The mount goes, as one that failed late does. */
	hold_root_line();
	CHECK(held_line != NULL);
	start = ticks;
	release_at = start + kern_ms_to_ticks(5000);
	during_sleep = release_held_later;
	volume->m_type->unmount(volume);
	during_sleep = NULL;
	printf("the mount went after %llu ticks\n", (unsigned long long)(ticks - start));

	/* Nothing uncommitted waits in the cache. */
	CHECK(held_line == NULL);
	CHECK(buf_dirty_lines(volume_disk) == 0);
	ANSWER(buf_sync(volume_disk), 0);
	found = 0;
	for (place = 0; place + 7U <= image_bytes; place++) {
		if (kern_memcmp(image + place, "dropped", 7) == 0)
			found = 1;
	}
	CHECK(!found);
}

/* Lets the line in use go once its time has come. */
static void
release_held_later(void)
{
	if (held_line == NULL || ticks < release_at)
		return;
	buf_release(held_line);
	held_line = NULL;
}

/*
 * A volume without a journal whose free blocks hold what a removed file
 * wrote: the blocks a new file grows by hold zeroes on the disk before any
 * data of the file reaches them, so it reads as zeroes after a power cut.
 */
static void
scenario_grown_zeroed(void)
{
	struct inode_data_extent extent;
	struct inode *file;
	uint8_t *before;
	size_t place;
	unsigned reused;

	/* Leaves the removed file's bytes in free blocks. */
	volume_mount(MOUNT_NO_JOURNAL);
	file = make_pattern("old", 262144);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	unlink_file("old", 0);
	ANSWER(mount_sync_all(), 0);
	before = malloc(image_bytes);
	CHECK(before != NULL);
	kern_memcpy(before, image, image_bytes);

	/* Grows a new file without writing its data. */
	reused = 0;
	file = make_empty("new");
	while (file->i_size < 262144) {
		ANSWER(file->i_op->data_map(file, file->i_size, 262144U - (uint64_t)file->i_size,
		    INODE_DATA_ALLOCATE, NULL, &extent), 0);
		CHECK(extent.kind == INODE_DATA_NEW && extent.length != 0);
		for (place = 0; place < extent.length; place += TEST_SECTOR) {
			if (before[(size_t)extent.sector * TEST_SECTOR + place] != 0)
				reused++;
		}
	}
	free(before);
	printf("%u sectors of the removed file were taken again\n", reused);
	CHECK(reused != 0);

	/* The pointers reach the disk; the data never does. */
	ANSWER(mount_sync_all(), 0);
	check_bytes(file, 0, 262144, 0, 0);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	file = find_file("new");
	check_bytes(file, 0, 262144, 0, 0);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/* The operations a journal-once round fails one write of. */
#define ONCE_APPEND		0
#define ONCE_CHMOD		1
#define ONCE_UNLINK		2
#define ONCE_RENAME		3
#define ONCE_OVERWRITE		4
#define ONCE_OPERATIONS		5

/* The most writes of an operation the scenario fails in turn. */
#define ONCE_WRITES		200U

/* Does one operation to "a" and answers its error. */
static int
once_operation(
	unsigned operation)
{
	static uint8_t data[4096];
	struct componentname component;
	struct componentname other;
	struct stat status;
	struct inode *inode;
	struct file file;
	ssize_t count;
	int error;

	component.cn_nameptr = "a";
	component.cn_namelen = 1;
	component.cn_flags = 0;
	other.cn_nameptr = "b";
	other.cn_namelen = 1;
	other.cn_flags = 0;
	if (operation == ONCE_UNLINK)
		return inode_unlink(volume->m_root, &component);
	if (operation == ONCE_RENAME)
		return inode_rename(volume->m_root, &component, volume->m_root, &other, 0);

	inode = find_file("a");
	if (operation == ONCE_CHMOD) {
		kern_memset(&status, 0, sizeof(status));
		status.st_mode = 0600;
		error = inode->i_op->setattr(inode, &status, INODE_ATTR_MODE);
	} else {
		kern_memset(&file, 0, sizeof(file));
		file.f_inode = inode;
		file.f_ops = inode->i_fop;
		kern_memset(data, 0x6b, sizeof(data));
		if (operation == ONCE_OVERWRITE)
			count = file.f_ops->pwrite(&file, data, sizeof(data), 0);
		else
			count = vm_resize_pwrite(&file, data, sizeof(data), 4096);
		error = 0;
		if (count != (ssize_t)sizeof(data))
			error = count < 0 ? (int)-count : EIO;
	}
	inode_release(inode);
	return error;
}

/* Whether the volume shows the operation done. */
static int
once_done(
	unsigned operation)
{
	static uint8_t data[4096];
	struct inode *inode;
	struct file file;
	uint64_t size;
	unsigned mode;
	int old_name;

	old_name = have_directory("a");
	if (operation == ONCE_UNLINK)
		return !old_name;
	if (operation == ONCE_RENAME) {
		CHECK(old_name != have_directory("b"));
		return !old_name;
	}

	CHECK(old_name);
	inode = find_file("a");
	size = (uint64_t)inode->i_size;
	mode = inode->i_mode & 07777U;
	if (operation == ONCE_CHMOD) {
		inode_release(inode);
		CHECK(mode == 0600U || mode == 0644U);
		return mode == 0600U;
	}

	if (operation == ONCE_OVERWRITE) {
		CHECK(size == 4096U);
		kern_memset(&file, 0, sizeof(file));
		file.f_inode = inode;
		file.f_ops = inode->i_fop;
		CHECK(file.f_ops->pread(&file, data, sizeof(data), 0) == (ssize_t)sizeof(data));
		if (data[0] != 0x6b || data[sizeof(data) - 1U] != 0x6b)
			check_pattern(inode, 4096);
		inode_release(inode);
		return data[0] == 0x6b && data[sizeof(data) - 1U] == 0x6b;
	}

	CHECK(size == 4096U || size == 8192U);
	if (size == 8192U) {
		kern_memset(&file, 0, sizeof(file));
		file.f_inode = inode;
		file.f_ops = inode->i_fop;
		CHECK(file.f_ops->pread(&file, data, sizeof(data), 4096) == (ssize_t)sizeof(data));
		CHECK(data[0] == 0x6b && data[sizeof(data) - 1U] == 0x6b);
	}
	inode_release(inode);
	return size == 8192U;
}

/*
 * One write or flush of an operation that fails, and only that one, leaves
 * what the operation answered: a success is on the disk, a failure changed
 * nothing, and the running volume shows the same as the next mount.  Every
 * request of each operation is failed in turn on a volume with the journal
 * at its end.  When the flush of a commit record fails, the disk may have
 * kept the record in its cache alone: no home is written before a flush
 * that works.
 */
static void
journal_once(void)
{
	uint8_t *base;
	struct inode *file;
	unsigned operation;
	unsigned wrong;
	unsigned k;
	int answer;
	int seen;
	int kept;
	int hit;

	volume_mount(0);
	file = make_pattern("a", 4096);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	base = calloc(1, image_bytes);
	CHECK(base != NULL);
	kern_memcpy(base, image, image_bytes);

	wrong = 0;
	early_homes = 0;
	each_request = record_ahead_of_homes;
	for (operation = 0; operation < ONCE_OPERATIONS; operation++) {
		for (k = 0; k < ONCE_WRITES; k++) {
			CHECK(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1) == 0);
			kern_memcpy(image, base, image_bytes);
			volume_mount(0);
			record_unsure = 0;
			fail_once = EIO;
			fail_after = (int)k;
			answer = once_operation(operation);
			hit = fail_after < 0;
			fail_after = -1;
			seen = once_done(operation);
			unmount_ends();
			disk_restarts();
			volume_mount(0);
			kept = once_done(operation);
			ANSWER(unmount("/vol", 0), 0);
			if (seen != (answer == 0) || kept != seen) {
				printf("journal-once: operation %u, request %u: answered %d, done %d, after the mount %d\n",
				       operation, k, answer, seen, kept);
				wrong++;
			}
			if (!hit) {
				CHECK(answer == 0);
				break;
			}
		}
		CHECK(k < ONCE_WRITES);
		printf("journal-once: operation %u: %u requests failed in turn\n", operation, k);
	}
	each_request = NULL;
	free(base);
	printf("journal-once: %u flushes of a commit record failed, %u homes written before one that worked\n",
	       records_unsure, early_homes);
	CHECK(records_unsure != 0);
	CHECK(early_homes == 0);
	CHECK(wrong == 0);
}

/* Counts the writes elsewhere than to a commit record whose flush failed, until a flush works. */
static void
record_ahead_of_homes(
	const struct bio *bio,
	int error)
{
	static uint64_t record;
	static int written;
	uint32_t n;

	if (bio->b_op == BIO_FLUSH) {
		if (error != 0 && written) {
			record_unsure = 1;
			records_unsure++;
		} else if (error == 0) {
			record_unsure = 0;
		}
		written = 0;
	}
	if (bio->b_op != BIO_WRITE || error != 0)
		return;
	if (record_unsure && bio->b_mapped_block != record)
		early_homes++;

	/* A commit record is a sector that starts with its magic, alone or in a line of the cache. */
	written = 0;
	for (n = 0; n < bio->b_block_count; n++) {
		if (kern_memcmp(image + (size_t)(bio->b_mapped_block + n) * TEST_SECTOR, "UFJC", 4) == 0) {
			record = bio->b_mapped_block;
			written = 1;
		}
	}
}

/* Each operation commits its group and writes it home before it answers. */
static void
scenario_journal_once(void)
{
	journal_once();
}

/* The same when the group is written home later. */
static void
scenario_journal_once_deferred(void)
{
	deferred_groups = 1;
	journal_once();
}

/*
 * A flush that fails loses what the disk's cache held since the last flush
 * that worked, and then the power goes: what an operation answered a success
 * for is on the medium, and what it answered a failure for is not.  Every
 * flush of each operation is failed in turn on a volume with the journal at
 * its end.
 */
static void
scenario_flush_lost(void)
{
	uint8_t *base;
	uint8_t *kept;
	struct inode *file;
	unsigned operation;
	unsigned wrong;
	unsigned k;
	int answer;
	int seen;
	int left;
	int hit;

	CHECK(partition_shift == 0 && partition_tail == 0);
	volume_mount(0);
	file = make_pattern("a", 4096);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	base = calloc(1, image_bytes);
	kept = calloc(1, image_bytes);
	medium = calloc(1, image_bytes);
	CHECK(base != NULL && kept != NULL && medium != NULL);
	kern_memcpy(base, image, image_bytes);

	wrong = 0;
	for (operation = 0; operation < ONCE_OPERATIONS; operation++) {
		for (k = 0; k < ONCE_WRITES; k++) {
			disk_restarts();
			kern_memcpy(image, base, image_bytes);
			volume_mount(0);

			/* What the mount wrote is on the medium. */
			kern_memcpy(medium, image, image_bytes);
			cache_count = 0;
			flush_after = (int)k;
			answer = once_operation(operation);
			hit = flush_after < 0;
			flush_after = -1;
			seen = once_done(operation);

			/* The power goes: the medium alone is left. */
			kern_memcpy(kept, medium, image_bytes);
			unmount_ends();
			disk_restarts();
			kern_memcpy(image, kept, image_bytes);
			kern_memcpy(medium, kept, image_bytes);
			cache_count = 0;
			volume_mount(0);
			left = once_done(operation);
			ANSWER(unmount("/vol", 0), 0);
			if (seen != (answer == 0) || left != seen) {
				printf("flush-lost: operation %u, flush %u: answered %d, done %d, after the cut %d\n",
				       operation, k, answer, seen, left);
				wrong++;
			}
			if (!hit) {
				CHECK(answer == 0);
				break;
			}
		}
		CHECK(k < ONCE_WRITES);
		printf("flush-lost: operation %u: %u flushes failed in turn\n", operation, k);
	}
	CHECK(wrong == 0);
}

/* The rounds of the driver's own flush: nobody waits, a flush waits, and one gets in before the report. */
#define CLOSE_ALONE		0
#define CLOSE_WAITER		1
#define CLOSE_REPORT_LATE	2
#define CLOSE_ROUNDS		3

/*
 * A driver flushes by itself when the disk is closed, and the disk fails it.
 * Every later fsync says so, and so does a flush that waited for the
 * driver's to end.  The last round is what a driver must not do: a flush it
 * lets in before the report covers the lost writes, and nobody hears of them.
 */
static void
scenario_flush_lost_driver_close(void)
{
	struct inode *file;
	unsigned round;
	int expected;
	int waiter;

	volume_mount(0);
	file = make_pattern("a", 4096);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	medium = calloc(1, image_bytes);
	CHECK(medium != NULL);

	for (round = 0; round < CLOSE_ROUNDS; round++) {
		/* The disk took a write no flush followed. */
		kern_memcpy(medium, image, image_bytes);
		cache_count = 0;
		ANSWER(once_operation(ONCE_OVERWRITE), 0);
		ANSWER(buf_sync(volume_disk), 0);
		CHECK(cache_count != 0);

		/* The driver's flush fails, and another flush is next. */
		expected = EROFS;
		waiter = EROFS;
		driver_loses_cache();
		if (round == CLOSE_REPORT_LATE) {
			waiter = bio_flush(volume_disk);
			expected = 0;
		}
		disk_flush_failed(volume_disk, EIO);
		if (round == CLOSE_WAITER)
			waiter = bio_flush(volume_disk);
		CHECK(waiter == expected);
		CHECK(disk_lost() == (expected != 0));

		/* The fsync that comes after answers the same, each time. */
		file = find_file("a");
		ANSWER(fsync_inode(file), expected);
		ANSWER(fsync_inode(file), expected);
		inode_release(file);

		/* The next round starts with the disk found anew. */
		unmount_ends();
		disk_restarts();
		volume_mount(0);
	}
	ANSWER(unmount("/vol", 0), 0);
}

/* Lets the disk lose what its cache holds, as a flush that fails does. */
static void
driver_loses_cache(void)
{
	struct bio bio;

	kern_memset(&bio, 0, sizeof(bio));
	bio.b_op = BIO_FLUSH;
	cache_request(&bio, EIO);
	CHECK(cache_count == 0);
}

/* The most flushes of a mount the scenario fails in turn. */
#define BOOT_FLUSHES		20U

/*
 * The machine starts after a power cut, and one flush of the first mount
 * fails.  When it lost writes, the next try is refused, the read-only mount
 * shows what was kept, and after a restart the volume is written again.
 */
static void
scenario_flush_lost_at_boot(void)
{
	uint8_t *crash;
	struct inode *file;
	unsigned lost;
	unsigned k;
	int answer;
	int hit;

	/* The volume a power cut leaves: its journal holds an fsync's change. */
	volume_mount(0);
	file = make_pattern("a", 4096);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	medium = calloc(1, image_bytes);
	crash = calloc(1, image_bytes);
	CHECK(medium != NULL && crash != NULL);
	kern_memcpy(medium, image, image_bytes);
	cache_count = 0;
	ANSWER(once_operation(ONCE_APPEND), 0);
	file = find_file("a");
	ANSWER(fsync_inode(file), 0);
	inode_release(file);
	kern_memcpy(crash, medium, image_bytes);
	unmount_ends();

	lost = 0;
	for (k = 0; k < BOOT_FLUSHES; k++) {
		disk_restarts();
		kern_memcpy(image, crash, image_bytes);
		kern_memcpy(medium, crash, image_bytes);
		cache_count = 0;

		/* The first try meets the flush. */
		flush_after = (int)k;
		answer = volume_mount_error("ufs", "vol", 0);
		hit = flush_after < 0;
		flush_after = -1;
		if (!hit) {
			ANSWER(answer, 0);
			ANSWER(unmount("/vol", 0), 0);
			break;
		}

		/* A flush that lost nothing leaves the next try as good as the first. */
		if (!disk_lost()) {
			if (answer == 0)
				unmount_ends();
			volume_mount(0);
			CHECK(once_done(ONCE_APPEND));
			ANSWER(unmount("/vol", 0), 0);
			continue;
		}

		/* One that did refuses every later try, but not the read-only one. */
		lost++;
		CHECK(answer != 0);
		ANSWER(volume_mount_error("ufs", "vol", 0), EROFS);
		ANSWER(volume_mount_error("ufs", "vol", 0), EROFS);
		volume_mount(MOUNT_READ_ONLY);
		CHECK(once_done(ONCE_APPEND));
		ANSWER(unmount("/vol", 0), 0);

		/* The restart finds what the medium kept. */
		disk_restarts();
		kern_memcpy(image, medium, image_bytes);
		cache_count = 0;
		volume_mount(0);
		CHECK(once_done(ONCE_APPEND));
		ANSWER(unmount("/vol", 0), 0);
	}
	CHECK(k < BOOT_FLUSHES);
	CHECK(lost != 0);
	printf("flush-lost-at-boot: %u flushes failed in turn, %u lost writes\n", k, lost);
}

/* Mounts the volume on a directory of the root as a type; answers what the mount said. */
static int
volume_mount_error(
	const char *type,
	const char *name,
	int flags)
{
	struct fat_mount_args args;
	struct path directory;
	struct mount *mounted;
	int error;

	kern_memset(&args, 0, sizeof(args));
	args.fspec = volume_disk->d_name;
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	mounted = NULL;
	error = mount_at(type, &directory, name, flags, &args, &mounted);
	path_release(&directory);
	if (error == 0)
		volume = mounted;
	return error;
}

/*
 * The flush that ends an fsync fails and the disk loses what it had taken:
 * that fsync says so, and none after it, of the same file or another one,
 * answers a success while the disk is not found anew.
 */
static void
scenario_flush_lost_fsync(void)
{
	struct inode *file;
	struct inode *other;
	int again;
	int elsewhere;

	flush_lost_start();
	file = find_file("a");
	other = find_file("b");
	flush_after = 0;
	CHECK(fsync_inode(file) != 0);
	CHECK(flush_after < 0);
	(void)fsync_inode(file);
	again = fsync_inode(file);
	elsewhere = fsync_inode(other);
	printf("the third fsync answered %d, another file's %d\n", again, elsewhere);
	CHECK(again != 0);
	CHECK(elsewhere != 0);
	CHECK(bio_flush(volume_disk) == EROFS);
	inode_release(file);
	inode_release(other);
	unmount_ends();
}

/* The same when a flush in the background, which nobody asks about, lost them. */
static void
scenario_flush_lost_silent(void)
{
	struct inode *file;
	int answer;

	flush_lost_start();
	flush_after = 0;
	CHECK(bio_flush(volume_disk) == EIO);
	file = find_file("a");
	answer = fsync_inode(file);
	printf("the fsync after it answered %d\n", answer);
	CHECK(answer != 0);
	inode_release(file);
	unmount_ends();
}

/* The errors the scenario below fails a flush with: the first ones may lose writes. */
#define ERRNO_CASES		9U
#define ERRNO_LOSING		4U

/*
 * A flush that fails with an error which may have lost writes leaves the disk
 * refusing every later flush; one with another error does not.  A failure
 * while no write waits loses nothing either.
 */
static void
scenario_flush_lost_errno(void)
{
	static const int errnos[ERRNO_CASES] = {
		EIO, ETIMEDOUT, ENXIO, EROFS,
		ENOMEM, EBUSY, EINTR, EAGAIN, EOPNOTSUPP
	};
	uint8_t *base;
	struct inode *file;
	unsigned n;
	int expected;

	/* Makes the volume every round starts from. */
	volume_mount(MOUNT_NO_JOURNAL);
	file = make_pattern("a", 4096);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	medium = calloc(1, image_bytes);
	base = calloc(1, image_bytes);
	CHECK(medium != NULL && base != NULL);
	kern_memcpy(base, image, image_bytes);

	/* Fails one flush with each error in turn. */
	for (n = 0; n < ERRNO_CASES; n++) {
		disk_restarts();
		kern_memcpy(image, base, image_bytes);
		kern_memcpy(medium, base, image_bytes);
		cache_count = 0;
		volume_mount(MOUNT_NO_JOURNAL);
		ANSWER(once_operation(ONCE_OVERWRITE), 0);
		ANSWER(buf_sync(volume_disk), 0);
		CHECK(cache_count != 0);
		flush_error = errnos[n];
		CHECK(bio_flush(volume_disk) == errnos[n]);
		flush_error = 0;
		expected = 0;
		if (n < ERRNO_LOSING)
			expected = EROFS;
		printf("after error %d the next flush is expected to answer %d\n", errnos[n], expected);
		CHECK(bio_flush(volume_disk) == expected);

		/* A failure right after a good flush, with nothing written, loses nothing. */
		if (n >= ERRNO_LOSING) {
			flush_error = EIO;
			CHECK(bio_flush(volume_disk) == EIO);
			flush_error = 0;
			CHECK(bio_flush(volume_disk) == 0);
		}
		unmount_ends();
	}
}

/* The rounds: no write after the driver's flush, one after it, and one under way as the driver reports. */
#define RESUME_NO_WRITE		0U
#define RESUME_WRITE_AFTER	1U
#define RESUME_WRITE_UNDER_WAY	2U
#define RESUME_ROUNDS		3U

/*
 * A driver flushes by itself before a sleep, and the first flush after the
 * resume fails once.  Nothing is lost when no write came since the driver's
 * flush; a write that did, or one not yet done as the driver reports, makes
 * it a loss.
 */
static void
scenario_flush_lost_after_resume(void)
{
	uint8_t *base;
	struct inode *file;
	struct bio bio;
	unsigned round;
	unsigned before;
	int expected;

	/* Makes the volume every round starts from. */
	volume_mount(MOUNT_NO_JOURNAL);
	file = make_pattern("a", 4096);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
	medium = calloc(1, image_bytes);
	base = calloc(1, image_bytes);
	CHECK(medium != NULL && base != NULL);
	kern_memcpy(base, image, image_bytes);

	/* Runs each round from the same volume. */
	for (round = 0; round < RESUME_ROUNDS; round++) {
		disk_restarts();
		kern_memcpy(image, base, image_bytes);
		kern_memcpy(medium, base, image_bytes);
		cache_count = 0;
		volume_mount(MOUNT_NO_JOURNAL);
		ANSWER(once_operation(ONCE_OVERWRITE), 0);
		ANSWER(buf_sync(volume_disk), 0);
		CHECK(cache_count != 0);

		/* The driver's flush before the sleep, which the disk layer only hears of. */
		kern_memset(&bio, 0, sizeof(bio));
		bio.b_op = BIO_FLUSH;
		cache_request(&bio, 0);
		if (round != RESUME_WRITE_UNDER_WAY)
			disk_flush_succeeded(volume_disk);

		/* What is written after the flush is not covered by it. */
		if (round != RESUME_NO_WRITE) {
			before = write_requests;
			if (round == RESUME_WRITE_UNDER_WAY)
				during_write = driver_reports_flush;
			ANSWER(once_operation(ONCE_OVERWRITE), 0);
			ANSWER(buf_sync(volume_disk), 0);
			during_write = NULL;
			CHECK(write_requests > before);
			CHECK(cache_count != 0);
		}

		/* The first flush after the resume fails once. */
		flush_error = EIO;
		CHECK(bio_flush(volume_disk) == EIO);
		flush_error = 0;
		expected = 0;
		if (round != RESUME_NO_WRITE)
			expected = EROFS;
		printf("in round %u the next flush is expected to answer %d\n", round, expected);
		CHECK(bio_flush(volume_disk) == expected);
		unmount_ends();
	}
}

/* The driver reports its flush while each write of the disk is still under way, the last one too. */
static void
driver_reports_flush(void)
{
	disk_flush_succeeded(volume_disk);
	during_write = driver_reports_flush;
}

/* Leaves the content of "a" in the cache of the disk alone, beside a file that is safe. */
static void
flush_lost_start(void)
{
	struct inode *file;

	volume_mount(MOUNT_NO_JOURNAL);
	file = make_pattern("a", 4096);
	inode_release(file);
	file = make_pattern("b", 4096);
	inode_release(file);
	ANSWER(mount_sync_all(), 0);
	medium = calloc(1, image_bytes);
	CHECK(medium != NULL);
	kern_memcpy(medium, image, image_bytes);
	cache_count = 0;
	ANSWER(once_operation(ONCE_OVERWRITE), 0);
	ANSWER(buf_sync(volume_disk), 0);
	CHECK(cache_count != 0);
}

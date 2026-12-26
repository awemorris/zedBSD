/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The time a shutdown spends on a volume whose writes fail.
 *
 * A preparation runs on one thread at a time: shutdown_limit_begin() records
 * it, and every function here does nothing for any other thread.  So what is
 * measured needs no lock.  The disk layer reports each request it waited for,
 * the mount layer reports each volume before and after its sync, and the page
 * write-back reports the result of each file.
 *
 * One preparation syncs every volume once, those with no record of a failure
 * first.  A volume that fails for the first time ends the pass over its files
 * at the first one that fails, and the rest waits for the next preparation;
 * one that failed at the last preparation too tries every file.  A volume
 * given up is left alone from then on.
 *
 * A walk over a volume's files takes each of them once, those never tried
 * first: from the oldest, and from the other end of those left after each of
 * them that fails, so that a run of broken files is stepped out of.  Two files
 * tried before with something still to write go ahead of them when the walk
 * retries first, or when none is left untried: the one tried the fewest times
 * and the newest of those, then the oldest.  The tried files left come last.
 *
 * A volume is charged for what failed: the time the failing requests of a
 * file, or of the file system's sync, took where it ended in an error, and
 * the time between two preparations it failed in without leaving fewer pages
 * to write.  A request that passed when written again within the same sync is
 * charged nothing, and neither is a volume that is still being written,
 * however slowly, for the wait between tries.  Every error counts, a passing one such as EBUSY or
 * ENOMEM too.
 *
 * A volume is judged after its sync, and after each file that failed.  A volume
 * that reaches the limit is given up only if it did not advance in this
 * preparation.  One that did starts its time again, and the rest of its files
 * wait for the next preparation: files that fail once each and pass at the
 * next try are all written, however many they are.
 *
 * A volume that did not advance but has files left to try rests until the next
 * preparation instead, without its time starting again: once, and once more if
 * a file never tried fails after a rest that a retried one caused, so that
 * until it writes on there are two rests at most.  After a rest, the walk also
 * waits for the second of the two retried files.  A file never tried that
 * fails once three quarters of the time are spent ends the walk early, before
 * the first rest, so that the retries of the next try have time.
 *
 * Progress is fewer dirty pages of files than ever, those given up included, or
 * fewer dirty lines of the buffer cache than since the pages last reached a new
 * least, even if more pages are dirty now; before a volume's first failure,
 * what it had when the preparation began is the measure.  A line written and
 * dirtied over again is no progress.
 *
 * A preparation that lasts is said on the screen by a thread made for it, so
 * that nobody takes the machine as stopped and turns it off: 5 s after it
 * began and every 10 s after that, naming the volume being written, with the
 * seconds since the first try, the files it has left of those it had and what
 * they came to when it began, the bytes written since the first try, and how
 * long nothing was written.  Every line says that turning the power off loses
 * what is left.  After a preparation that fails, its caller says what it wrote
 * and what is left, and its thread goes on saying that another try is waited
 * for until the next preparation's thread takes over, or for two minutes.
 * Where no thread can be made, the earlier one goes on, or the one made at
 * boot and kept unstarted speaks for one preparation.  The threads read only
 * what is written atomically here, hold no lock and end by themselves.  A
 * preparation long after the last one counts anew.
 */

#include <kern/shutdown-limit.h>
#include <kern/atomic.h>
#include <kern/clock.h>
#include <kern/disk.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/mount.h>
#include <kern/page.h>
#include <kern/text-display.h>
#include <kern/thread.h>
#include <kern/vm-object.h>
#include <uapi/errno.h>

/* How long a preparation lasts before it is said, and between two times it is said. */
#define SHUTDOWN_NOTICE_FIRST_MS	5000ULL
#define SHUTDOWN_NOTICE_NEXT_MS		10000ULL

/* A preparation this long after the last one counts what the screen says anew. */
#define SHUTDOWN_NOTICE_FRESH_MS	120000ULL

/*
 * How long after a failed preparation its thread goes on saying that another
 * try is waited for.  It has to be longer than the longest pause between two
 * tries of init, which is a minute.
 */
#define SHUTDOWN_NOTICE_REST_MS		120000ULL

/* What every line of the notice ends with. */
#define SHUTDOWN_NOTICE_KEEP_ON "do not turn the power off, or what is left is lost"

/*
 * The parts a kernel may be built without.
 *
 * A kernel without threads measures nothing, one without the page write-back
 * counts no dirty page, and one without the buffer cache no dirty line; every
 * call site tests the symbol first.
 */
extern struct thread *thread_current(void) __attribute__((weak));
extern uint64_t vm_object_mount_dirty_pages(struct mount *, uint64_t *) __attribute__((weak));
extern uint64_t buf_dirty_lines(struct disk *) __attribute__((weak));

/*
 * The thread that prepares the shutdown, NULL while none does.
 *
 * Every thread that waits for a request reads it, so it is read and written
 * atomically.  The number of the preparation and the volume being written are
 * atomic too, as the notice reads them; the rest is that thread's alone.
 */
static struct thread *watched;

/*
 * The number of this preparation, when the last one ended, and the ticks
 * between the two that count.  The number is 0 before the first one, which a
 * volume's record uses for never seen.
 */
static unsigned round_number;
static volatile uint64_t round_ended;
static uint64_t round_gap;

/* How long a volume may hold this preparation, in milliseconds. */
static uint64_t round_limit;

/*
 * The ticks failing requests took that no volume was charged yet, and the
 * tick up to which they are counted, so that requests that ran at the same
 * time are counted once.
 */
static uint64_t pending;
static uint64_t counted_until;

/*
 * The number the last walk over a volume's files was given.  Each walk gets
 * its own, so that two walks in one preparation each take every file; only the
 * preparing thread reads and writes it.
 */
static unsigned pass_number;

/* What judging a volume past its time answers; 0 while it has time left. */
#define JUDGED_REST		1	/* it wrote on: the rest waits for the next preparation */
#define JUDGED_GIVEN_UP		2	/* the shutdown goes on without it */

/*
 * What the notice names.  The preparing thread writes them and the notice
 * reads them without a lock: a change in between garbles one line at most, as
 * the last byte of each name is never written.
 */
static struct mount *writing;
static char writing_path[64];
static char writing_disk[DISK_NAME_MAX];

/*
 * What the lines on the screen count: the tick the first of the preparations
 * that follow one another began, the bytes written since, the tick the last of
 * them was written, and what the volume being written had left at its last
 * count.  Read and written atomically, as the notice reads them.
 */
static volatile uint64_t first_started;
static volatile uint64_t written_bytes;
static volatile uint64_t written_at;
static volatile uint64_t writing_left;

/* The bytes written before this preparation, and what its failed volumes have left. */
static uint64_t round_written;
static uint64_t round_left;

/*
 * The files left of the volume being written, those it was counted from, and
 * the files left of the volumes that failed in this preparation.  Read and
 * written atomically, as the notice reads them.
 */
static volatile uint64_t writing_files;
static volatile uint64_t writing_files_begun;
static volatile uint64_t round_files;

/*
 * Which thread says the lines, by the number of the preparation it was
 * started for, and whether another try is waited for after the last one.
 * Read and written atomically.
 */
static unsigned notice_speaker;
static unsigned resting;

/*
 * The thread made at boot and not started, NULL once it was, and the
 * preparation it was started for, written once before that.  Only the thread
 * that boots and, later, the one preparing thread touch the first.
 */
static struct thread *spare;
static unsigned spare_round;

static void notice_main(void *argument);
static void notice_spare(void *argument);
static void notice_say(uint64_t now);
static void show_files(struct shutdown_limit *limit);
static uint64_t size_of(uint64_t bytes, const char **unit);
static int notice_current(unsigned round);
static int preparing(void);
static int judge(struct mount *mount, unsigned what);
static int note_progress(struct mount *mount, struct shutdown_limit *limit);
static void count_left(struct mount *mount, struct shutdown_limit *limit, uint64_t *left, uint64_t *lines);

/*
 * Makes the thread that says the lines of a shutdown that cannot make one, and
 * keeps it unstarted: the kernel counts one more thread from boot on.  When it
 * is started it is queued on the CPU it was made on, the one that booted.
 * Where it cannot be made, such a shutdown has no thread for its lines.
 */
void
shutdown_limit_init(
	void)
{
	int error;

	/* Keeps none where it cannot be made. */
	error = kthread_create(notice_spare, NULL, SCHED_PRIORITY_DEFAULT, &spare);
	if (error != 0)
		spare = NULL;
}

/*
 * Starts measuring the current thread for one preparation.
 */
void
shutdown_limit_begin(
	uint64_t limit_ms)
{
	struct thread *thread;
	uint64_t gap_limit;
	uint64_t fresh_limit;
	uint64_t now;
	int error;

	/* A kernel without threads is not measured. */
	if (thread_current == NULL)
		return;

	/* Counts what passed since the last try. */
	gap_limit = kern_ms_to_ticks(SHUTDOWN_LIMIT_GAP_MS);
	round_gap = 0;
	if (round_number != 0)
		round_gap = clock_ticks() - atomic_u64_load_acquire(&round_ended);

	/* The first try, and one long after the last, count the screen's seconds and bytes anew. */
	fresh_limit = kern_ms_to_ticks(SHUTDOWN_NOTICE_FRESH_MS);
	if (round_number == 0 || round_gap > fresh_limit) {
		now = clock_ticks();
		atomic_u64_store_release(&first_started, now);
		atomic_u64_store_release(&written_at, now);
		atomic_u64_store_release(&written_bytes, 0);
	}
	round_written = atomic_u64_load_acquire(&written_bytes);
	round_left = 0;
	atomic_u64_store_release(&round_files, 0);

	/* No more than one gap counts for a volume. */
	if (round_gap > gap_limit)
		round_gap = gap_limit;

	/* Numbers this preparation and takes its limit. */
	__atomic_store_n(&round_number, round_number + 1U, __ATOMIC_RELEASE);
	round_limit = limit_ms;

	/* Forgets what an earlier try left uncharged, and watches this thread from here on. */
	pending = 0;
	__atomic_store_n(&watched, thread_current(), __ATOMIC_RELEASE);

	/* Says on the screen if this lasts. */
	error = kthread_create(notice_main, (void *)(uintptr_t)round_number, SCHED_PRIORITY_DEFAULT, &thread);

	/* Without the memory for a thread, the one kept from boot says it, once. */
	if (error != 0 && spare != NULL) {
		thread = spare;
		spare = NULL;
		spare_round = round_number;
		error = 0;
	}

	/* A new thread takes over from an earlier one; without one, the earlier one goes on. */
	if (error == 0) {
		__atomic_store_n(&notice_speaker, round_number, __ATOMIC_RELEASE);
		kern_thread_start_detached(thread);
	}
}

/*
 * Ends the measurement once the preparation writes no more.  Where it failed
 * and is to be tried again, its lines go on until the next one.
 */
void
shutdown_limit_end(
	int again)
{
	unsigned waited;
	int measured;

	/* Only the measured thread ends it. */
	measured = preparing();
	if (!measured)
		return;

	/* Notes when this try ended and whether another is waited for, then stops watching. */
	__atomic_store_n(&writing, NULL, __ATOMIC_RELEASE);
	atomic_u64_store_release(&round_ended, clock_ticks());
	waited = 0;
	if (again)
		waited = 1;
	__atomic_store_n(&resting, waited, __ATOMIC_RELEASE);
	__atomic_store_n(&watched, NULL, __ATOMIC_RELEASE);
}

/*
 * Counts the time of a request that was waited for, if it failed.
 *
 * Requests that ran at the same time are waited for one after another; the
 * time already counted for an earlier one is not counted again, and the time
 * a successful one covered is not counted as failure.
 */
void
shutdown_limit_request(
	uint64_t submitted,
	int error)
{
	uint64_t now;
	int measured;

	/* Another thread's requests are not the shutdown's time. */
	measured = preparing();
	if (!measured)
		return;

	/* Counts a failure from the submission, or from where an earlier count ended. */
	now = clock_ticks();
	if (error != 0) {
		if (submitted < counted_until)
			submitted = counted_until;
		if (now > submitted)
			pending += now - submitted;
	}

	/* Success or not, the time up to here is accounted for. */
	counted_until = now;
}

/*
 * Counts the bytes of a request that was written, for the lines on the screen.
 */
void
shutdown_limit_written(
	uint64_t bytes)
{
	uint64_t now;
	int measured;

	/* Another thread's writes are not the shutdown's. */
	measured = preparing();
	if (!measured)
		return;

	/* Adds them, and notes that the disk took something now. */
	(void)atomic_u64_fetch_add_relaxed(&written_bytes, bytes);
	now = clock_ticks();
	atomic_u64_store_release(&written_at, now);
}

/*
 * Begins one volume's part of a preparation.
 */
void
shutdown_limit_volume(
	struct mount *mount)
{
	struct shutdown_limit *limit;
	const char *disk;
	uint64_t pages;
	uint64_t lines;
	int measured;

	/* Only a preparation keeps a volume's record. */
	measured = preparing();
	if (!measured)
		return;

	/* Names the volume for the notice, taking the name away while it changes. */
	__atomic_store_n(&writing, NULL, __ATOMIC_RELEASE);
	disk = "-";
	if (mount->m_disk != NULL)
		disk = mount->m_disk->d_name;
	kern_strncpy(writing_path, mount->m_path, sizeof(writing_path) - 1U);
	kern_strncpy(writing_disk, disk, sizeof(writing_disk) - 1U);

	/* What failed before this volume's turn is not its own. */
	limit = &mount->m_shutdown;
	pending = 0;
	if (limit->seen == 0)
		limit->dropped_before = atomic_u64_load_acquire(&mount->m_pages_dropped);
	limit->seen = round_number;

	/* A preparation with another limit counts the time of a volume still held from the start. */
	if (limit->counted_for != round_limit && !limit->gave_up) {
		limit->counted_for = round_limit;
		limit->failing = 0;
		limit->waiting = 0;
		limit->failed = 0;
		limit->rested = 0;
		limit->retry_first = 0;
	}

	/* No file of this walk has failed yet. */
	limit->more = 0;

	/* Counts what it has; before its first failure, that is what progress is measured from. */
	count_left(mount, limit, &pages, &lines);
	if (limit->failed == 0) {
		limit->least = pages;
		limit->least_lines = 0;
	}

	/* Gives the screen what it has left, which this preparation counts from. */
	atomic_u64_store_release(&writing_left, limit->dirty_left);
	limit->files_begun = limit->files_left;
	show_files(limit);
	__atomic_store_n(&writing, mount, __ATOMIC_RELEASE);
}

/*
 * Numbers a walk over a volume's files for the preparation, and says whether
 * the walk retries before it tries files never tried.
 *
 * Reports 0 for a walk that is not the preparation's, or of a volume given up:
 * such a walk keeps no marks on the files and takes them in their own order.
 */
unsigned
shutdown_limit_pass(
	struct mount *mount,
	int *retry_first)
{
	int measured;

	/* Only the preparing thread's walk of a volume is numbered. */
	if (mount == NULL)
		return 0;
	measured = preparing();
	if (!measured)
		return 0;

	/* A volume given up is only emptied. */
	if (mount->m_shutdown.gave_up)
		return 0;

	/* The order the volume's last rest asked for. */
	*retry_first = 0;
	if (mount->m_shutdown.retry_first)
		*retry_first = 1;

	/* Succeeded: the walk has a number of its own. */
	pass_number++;
	return pass_number;
}

/*
 * Takes the result of one file's sync, and tells whether the pass over the
 * volume's files ends here.
 *
 * A volume that fails for the first time ends its pass, so that its other
 * files are tried at the next preparation, after the volumes that take their
 * data; one that failed at the last preparation too goes on to every file.
 * The mark is what the walk says of the file (SHUTDOWN_FILE_*), 0 from a walk
 * without a number.  The caller holds none of the file system's locks, as the
 * stop may take them.  Reports 0 outside a preparation.
 */
int
shutdown_limit_file(
	struct mount *mount,
	int error,
	unsigned what)
{
	struct shutdown_limit *limit;
	int measured;
	int failed;
	int over;

	/* Nothing but a shutdown gives a volume up. */
	if (mount == NULL)
		return 0;
	measured = preparing();
	if (!measured)
		return 0;

	/* A file that was written, or one of a volume given up, is charged nothing. */
	limit = &mount->m_shutdown;
	if (error == 0 || limit->gave_up) {
		pending = 0;

		/* The screen counts one file less once one is written. */
		if (error == 0 && (what & SHUTDOWN_FILE_DIRTY) != 0 && limit->files_left != 0) {
			limit->files_left--;
			show_files(limit);
		}
		return 0;
	}

	/* Notes whether files were left for the walk at this failure. */
	limit->more = 0;
	if ((what & SHUTDOWN_FILE_MORE) != 0)
		limit->more = 1;

	/* Charges what failed; a volume that has had its time ends its pass. */
	over = judge(mount, what);

	/* Judging may have counted its files again. */
	show_files(limit);
	if (over)
		return 1;

	/* A volume new to failing leaves its other files to the next preparation. */
	failed = shutdown_limit_failed(mount);
	if (!failed)
		return 1;

	/* Succeeded: the pass goes on to the next file. */
	return 0;
}

/*
 * Tells whether a volume failed at the last preparation.
 */
int
shutdown_limit_failed(
	const struct mount *mount)
{
	const struct shutdown_limit *limit;

	/* No volume, no failure. */
	if (mount == NULL)
		return 0;

	/* 0 says it never failed, though 0 and one more make the first number. */
	limit = &mount->m_shutdown;
	if (limit->failed == 0)
		return 0;

	/* It failed, but not at the preparation before this one. */
	if (limit->failed + 1U != round_number)
		return 0;

	/* Succeeded: it failed at the last preparation. */
	return 1;
}

/*
 * Takes the result of one volume's sync, and reports what of it still holds
 * the shutdown: nothing once the volume is given up.
 */
int
shutdown_limit_settle(
	struct mount *mount,
	int error)
{
	struct shutdown_limit *limit;
	int advanced;
	int measured;
	int over;

	/* Leaves the result as it is outside a shutdown. */
	measured = preparing();
	if (!measured)
		return error;
	limit = &mount->m_shutdown;

	/* The notice names no volume between two of them. */
	__atomic_store_n(&writing, NULL, __ATOMIC_RELEASE);

	/* Keeps the reason of a failure; the time of a volume given up is no longer counted. */
	if (error != 0)
		limit->error = error;

	/* The first failure in this preparation looks at the time since the last one. */
	if (error != 0 && !limit->gave_up) {
		/* A volume that wrote more than before is still being written, and waits for nothing. */
		advanced = note_progress(mount, limit);
		if (!advanced && limit->failed != 0) {
			/* It failed before and wrote nothing since. */
			limit->waiting += round_gap;
		}
		limit->failed = round_number;
	}

	/* A volume that was written holds nothing, and what passed on the way is not counted. */
	if (error == 0 && !limit->gave_up) {
		pending = 0;
		return 0;
	}

	/* Holds the shutdown only while the volume has time left. */
	over = judge(mount, 0);
	if (over == JUDGED_GIVEN_UP)
		return 0;

	/* Reports why the volume still holds the shutdown, and adds up what is left of it. */
	if (error != 0) {
		round_left += limit->dirty_left;
		(void)atomic_u64_fetch_add_relaxed(&round_files, limit->files_left);
		return error;
	}

	/* Succeeded: the volume is written. */
	return 0;
}

/*
 * Tells whether the shutdown went on without a volume.
 */
int
shutdown_limit_gave_up(
	const struct mount *mount)
{
	/* No volume, none given up. */
	if (mount == NULL)
		return 0;

	/* A volume within its time, or never measured. */
	if (!mount->m_shutdown.gave_up)
		return 0;

	/* Succeeded: the volume was given up. */
	return 1;
}

/*
 * Writes once in the log what giving a volume up cost.
 */
void
shutdown_limit_tell(
	struct mount *mount)
{
	struct shutdown_limit *limit;
	uint64_t dropped;

	/* Says nothing of a volume not given up, or one already told of. */
	limit = &mount->m_shutdown;
	if (!limit->gave_up || limit->told)
		return;
	limit->told = 1;

	/* Names the volume, the time it cost and what was lost. */
	dropped = atomic_u64_load_acquire(&mount->m_pages_dropped) - limit->dropped_before;
	kern_logf("mount: %s: the shutdown gives up on this volume: failed requests took %llu ms, waiting between tries %llu ms, %llu pages still dirty then, %llu pages dropped (error %d)\n",
		  mount->m_path,
		  (unsigned long long)kern_ticks_to_ms(limit->failing),
		  (unsigned long long)kern_ticks_to_ms(limit->waiting),
		  (unsigned long long)limit->dirty_left,
		  (unsigned long long)dropped,
		  limit->error);
}

/*
 * Says on the screen, after a preparation that failed, what it wrote, what is
 * left, and that it is tried again.  The thread that made the preparation
 * calls it.
 */
void
shutdown_limit_retry(
	void)
{
	const char *unit;
	const char *left_unit;
	uint64_t now;
	uint64_t first;
	uint64_t seconds;
	uint64_t written;
	uint64_t left;
	uint64_t files;

	/* The time since the first try; a clock set back before it counts none. */
	now = clock_ticks();
	first = atomic_u64_load_acquire(&first_started);
	seconds = 0;
	if (now > first)
		seconds = kern_ticks_to_ms(now - first) / 1000U;

	/* What this try wrote, and what the volumes that failed in it have left. */
	written = size_of(atomic_u64_load_acquire(&written_bytes) - round_written, &unit);
	left = size_of(round_left * KERN_PAGE_SIZE, &left_unit);

	/* Nothing is left but a disk that did not confirm it. */
	if (left == 0) {
		kern_logf("shutdown: after %llu s, this try wrote %llu %s; a disk has not confirmed everything yet; trying again soon; " SHUTDOWN_NOTICE_KEEP_ON "\n",
			  (unsigned long long)seconds,
			  (unsigned long long)written,
			  unit);
		return;
	}

	/* No file is left, only what the disks' file systems keep of their own. */
	files = atomic_u64_load_acquire(&round_files);
	if (files == 0) {
		kern_logf("shutdown: after %llu s, this try wrote %llu %s; no files left, about %llu %s of the disks' own records; trying again soon; " SHUTDOWN_NOTICE_KEEP_ON "\n",
			  (unsigned long long)seconds,
			  (unsigned long long)written,
			  unit,
			  (unsigned long long)left,
			  left_unit);
		return;
	}

	/* Files are left. */
	kern_logf("shutdown: after %llu s, this try wrote %llu %s; files left %llu, about %llu %s; trying again soon; " SHUTDOWN_NOTICE_KEEP_ON "\n",
		  (unsigned long long)seconds,
		  (unsigned long long)written,
		  unit,
		  (unsigned long long)files,
		  (unsigned long long)left,
		  left_unit);
}

/*
 * Says on the screen that the disks are still written, or that another try is
 * waited for: from 5 s after the preparation the thread was started for began
 * and every 10 s after that, until a later thread takes over or nothing more
 * is to come.
 */
static void
notice_main(
	void *argument)
{
	unsigned round;
	uint64_t deadline;
	uint64_t now;
	int current;
	int revealed;

	/* The preparation this thread was started for, and when it first speaks. */
	round = (unsigned)(uintptr_t)argument;
	deadline = clock_ticks() + kern_ms_to_ticks(SHUTDOWN_NOTICE_FIRST_MS);
	revealed = 0;

	/* Speaks at each deadline while it is the one to speak. */
	for (;;) {
		current = notice_current(round);
		if (!current)
			return;

		/* A sleep may end early. */
		now = clock_ticks();
		if (now < deadline) {
			kern_thread_sleep_until(deadline);
			continue;
		}

		/* A quiet start hides the log; it is shown before the first line. */
		if (!revealed) {
			kern_text_reveal();
			revealed = 1;
		}

		/* Showing it takes a while, in which the preparation may have ended. */
		current = notice_current(round);
		if (!current)
			return;

		/* Says which volume is written, how much was and what is left. */
		now = clock_ticks();
		notice_say(now);

		/* The next line is counted from now, so that late ones do not come at once. */
		deadline = clock_ticks() + kern_ms_to_ticks(SHUTDOWN_NOTICE_NEXT_MS);
	}
}

/* The thread made at boot speaks for the preparation it was started for. */
static void
notice_spare(
	void *argument)
{
	(void)argument;

	/* It was told which preparation before it was started. */
	notice_main((void *)(uintptr_t)spare_round);
}

/* Says one line of a preparation that lasts, or of the wait after one that failed. */
static void
notice_say(
	uint64_t now)
{
	char idle_text[48];
	char left_text[112];
	const char *doing;
	const char *unit;
	const char *left_unit;
	struct thread *thread;
	struct mount *named;
	uint64_t first;
	uint64_t seconds;
	uint64_t last;
	uint64_t idle;
	uint64_t written;
	uint64_t left;
	uint64_t files;
	uint64_t begun;

	/* The time since the first try; a clock set back before it counts none. */
	first = atomic_u64_load_acquire(&first_started);
	seconds = 0;
	if (now > first)
		seconds = kern_ticks_to_ms(now - first) / 1000U;

	/* Between two tries, what the last one left waits for the next. */
	thread = __atomic_load_n(&watched, __ATOMIC_ACQUIRE);
	if (thread == NULL) {
		files = atomic_u64_load_acquire(&round_files);
		if (files == 0) {
			kern_logf("shutdown: waiting to try again after %llu s: a disk has not confirmed everything yet; " SHUTDOWN_NOTICE_KEEP_ON "\n",
				  (unsigned long long)seconds);
			return;
		}
		kern_logf("shutdown: waiting to try again after %llu s: files left %llu; " SHUTDOWN_NOTICE_KEEP_ON "\n",
			  (unsigned long long)seconds,
			  (unsigned long long)files);
		return;
	}

	/* A disk that took nothing for a while is not said to be written; a write may end as this looks. */
	written = size_of(atomic_u64_load_acquire(&written_bytes), &unit);
	doing = "writing";
	idle_text[0] = '\0';
	last = atomic_u64_load_acquire(&written_at);
	idle = 0;
	if (now > last)
		idle = kern_ticks_to_ms(now - last);
	if (idle >= SHUTDOWN_NOTICE_FIRST_MS) {
		doing = "trying to write";
		(void)kern_snprintf(idle_text, sizeof(idle_text), ", nothing in the last %llu s",
				    (unsigned long long)(idle / 1000U));
	}

	/* No volume is written now: the disks are flushed, or one volume follows another. */
	named = __atomic_load_n(&writing, __ATOMIC_ACQUIRE);
	if (named == NULL) {
		kern_logf("shutdown: still %s the disks out after %llu s: %llu %s written%s; " SHUTDOWN_NOTICE_KEEP_ON "\n",
			  doing,
			  (unsigned long long)seconds,
			  (unsigned long long)written,
			  unit,
			  idle_text);
		return;
	}

	/* What the volume has left: its files, or only what belongs to none. */
	files = atomic_u64_load_acquire(&writing_files);
	begun = atomic_u64_load_acquire(&writing_files_begun);
	left = size_of(atomic_u64_load_acquire(&writing_left) * KERN_PAGE_SIZE, &left_unit);
	(void)kern_snprintf(left_text, sizeof(left_text), "no files left, only the volume's own records");
	if (files != 0) {
		(void)kern_snprintf(left_text, sizeof(left_text), "files left %llu of %llu (%llu %s when this try began)",
				    (unsigned long long)files,
				    (unsigned long long)begun,
				    (unsigned long long)left,
				    left_unit);
	}

	/* Succeeded: the line names the volume. */
	kern_logf("shutdown: still %s %s (%s) after %llu s: %s, %llu %s written%s; " SHUTDOWN_NOTICE_KEEP_ON "\n",
		  doing,
		  writing_path,
		  writing_disk,
		  (unsigned long long)seconds,
		  left_text,
		  (unsigned long long)written,
		  unit,
		  idle_text);
}

/* Gives a number of bytes in KiB, or in MiB from ten of them on. */
static uint64_t
size_of(
	uint64_t bytes,
	const char **unit)
{
	/* A small amount. */
	if (bytes < 10U * 1024U * 1024U) {
		*unit = "KiB";
		return bytes / 1024U;
	}

	/* Succeeded: a large one. */
	*unit = "MiB";
	return bytes / (1024U * 1024U);
}

/*
 * Tells whether the thread started for a preparation is still the one to
 * speak: no later thread has taken over, and a preparation runs or another
 * try is still waited for.
 */
static int
notice_current(
	unsigned round)
{
	struct thread *thread;
	unsigned speaker;
	unsigned waited;
	uint64_t ended;
	uint64_t now;
	uint64_t longest;

	/* A later thread has taken over. */
	speaker = __atomic_load_n(&notice_speaker, __ATOMIC_ACQUIRE);
	if (speaker != round)
		return 0;

	/* A preparation runs. */
	thread = __atomic_load_n(&watched, __ATOMIC_ACQUIRE);
	if (thread != NULL)
		return 1;

	/* The last one ended for good. */
	waited = __atomic_load_n(&resting, __ATOMIC_ACQUIRE);
	if (!waited)
		return 0;

	/* A try that does not come is not waited for without end. */
	ended = atomic_u64_load_acquire(&round_ended);
	now = clock_ticks();
	longest = kern_ms_to_ticks(SHUTDOWN_NOTICE_REST_MS);
	if (now > ended && now - ended > longest)
		return 0;

	/* Succeeded: the next try is waited for. */
	return 1;
}

/* Tells whether the current thread is the one that prepares the shutdown. */
static int
preparing(
	void)
{
	struct thread *thread;
	struct thread *current;

	/* No preparation runs, or there are no threads. */
	thread = __atomic_load_n(&watched, __ATOMIC_ACQUIRE);
	if (thread == NULL || thread_current == NULL)
		return 0;

	/* Another thread. */
	current = thread_current();
	if (thread != current)
		return 0;

	/* Succeeded: this thread prepares the shutdown. */
	return 1;
}

/*
 * Charges a volume what failed since the last look.  Past its time, it goes on
 * to the next preparation with a volume that advanced in this one, or that
 * still has files to try and has not rested twice since it wrote on, and gives
 * up one that has neither.  The mark is what the walk said of the failed file,
 * 0 for the volume's own sync.
 */
static int
judge(
	struct mount *mount,
	unsigned what)
{
	struct shutdown_limit *limit;
	uint64_t allowed;
	uint64_t spent;
	int advanced;
	int fresh;
	int early;
	int rest;

	/* A volume given up keeps the time it was given up with. */
	limit = &mount->m_shutdown;
	if (limit->gave_up) {
		pending = 0;
		return JUDGED_GIVEN_UP;
	}

	/* Charges what failed since the last look. */
	limit->failing += pending;
	pending = 0;
	allowed = kern_ms_to_ticks(round_limit);
	spent = limit->failing + limit->waiting;

	/* A file never tried that failed late, before the first rest, ends the walk early. */
	fresh = 0;
	if ((what & SHUTDOWN_FILE_FRESH) != 0)
		fresh = 1;
	early = 0;
	if (fresh && limit->rested == 0 && limit->failed != 0 && spent >= allowed - allowed / 4U)
		early = 1;

	/* A volume within its time still holds the shutdown. */
	if (spent < allowed && !early)
		return 0;

	/* A walk that was ended at this preparation stays ended. */
	if (limit->rested == round_number)
		return JUDGED_REST;

	/* Counts what is left again before it gives up; a volume that wrote on waits for nothing more. */
	advanced = note_progress(mount, limit);
	if (advanced) {
		/* One that is only late for an early end goes on within its time. */
		if (spent < allowed)
			return 0;
		limit->failing = 0;
		return JUDGED_REST;
	}

	/* After a rest, the walk also waits for the second of its retried files. */
	if (limit->rested != 0 && (what & SHUTDOWN_FILE_RETRY) != 0)
		return 0;

	/*
	 * A volume with files left to try rests until the next preparation: at
	 * first, and once more when a file never tried fails although the
	 * retries did not go first.
	 */
	rest = 0;
	if (early) {
		rest = 1;
	} else if (limit->more) {
		if (limit->rested == 0)
			rest = 1;
		else if (fresh && !limit->retry_first)
			rest = 1;
	}

	/* The next walk retries first if the file that ended this one had never been tried. */
	if (rest) {
		limit->rested = round_number;
		limit->retry_first = (unsigned)fresh;
		return JUDGED_REST;
	}

	/* Notes the pages that are still to be written. */
	if (vm_object_mount_dirty_pages != NULL)
		limit->dirty_left = vm_object_mount_dirty_pages(mount, &limit->files_left);

	/* Refuses the volume's writes from now on, where the file system can. */
	limit->gave_up = 1;
	if (mount->m_type != NULL && mount->m_type->stop != NULL)
		mount->m_type->stop(mount, "the shutdown could not write it in time", ETIMEDOUT);

	/* Succeeded: the shutdown goes on without the volume. */
	return JUDGED_GIVEN_UP;
}

/*
 * Counts what a volume has left to write, with what it gave up, and tells
 * whether it advanced in this preparation; its waiting ends if so.
 */
static int
note_progress(
	struct mount *mount,
	struct shutdown_limit *limit)
{
	uint64_t left;
	uint64_t lines;

	/* The pages and the lines still to be written. */
	count_left(mount, limit, &left, &lines);

	/* Fewer pages than ever before, or fewer lines since: it advanced in this preparation. */
	if (left < limit->least || lines < limit->least_lines) {
		if (left < limit->least)
			limit->least = left;
		limit->least_lines = lines;
		limit->advanced = round_number;

		/* It wrote on, so it may rest again, and one that had failed retries first. */
		limit->rested = 0;
		limit->retry_first = 0;
		if (limit->failed != 0)
			limit->retry_first = 1;
	}

	/* A volume that did not advance; before its first failure, the measure moves with it. */
	if (limit->advanced != round_number) {
		if (limit->failed == 0) {
			limit->least = left;
			limit->least_lines = lines;
		}
		return 0;
	}

	/* Succeeded: it advanced, and waits for nothing. */
	limit->waiting = 0;
	return 1;
}

/*
 * Gives the screen the files the volume being written has left, of those it was
 * counted from.  A count that finds more than that raises what they are of.
 */
static void
show_files(
	struct shutdown_limit *limit)
{
	/* What the files left are of is never fewer than they. */
	if (limit->files_begun < limit->files_left)
		limit->files_begun = limit->files_left;

	/* The notice reads both. */
	atomic_u64_store_release(&writing_files, limit->files_left);
	atomic_u64_store_release(&writing_files_begun, limit->files_begun);
}

/*
 * Counts the pages of a volume still to be written with those it gave up, and
 * the dirty lines of its disk, and keeps what the screen says is left.
 */
static void
count_left(
	struct mount *mount,
	struct shutdown_limit *limit,
	uint64_t *left,
	uint64_t *lines)
{
	uint64_t dropped;
	uint64_t pages;

	/* What it gave up is still not written. */
	dropped = atomic_u64_load_acquire(&mount->m_pages_dropped) - limit->dropped_before;
	pages = 0;
	limit->files_left = 0;
	if (vm_object_mount_dirty_pages != NULL)
		pages = vm_object_mount_dirty_pages(mount, &limit->files_left);
	*left = dropped + pages;

	/* The lines of the buffer cache still to be written. */
	*lines = 0;
	if (buf_dirty_lines != NULL && mount->m_disk != NULL)
		*lines = buf_dirty_lines(mount->m_disk);

	/* What the screen says is left of it: not what it gave up, which is not tried again. */
	limit->dirty_left = pages + *lines;
}

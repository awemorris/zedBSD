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
 * Progress is fewer dirty pages of files, those given up included, or as few
 * with fewer dirty lines of the buffer cache; when the pages reach a new
 * least, the lines are counted from there.  A line written and dirtied over
 * again is no progress.
 *
 * A preparation that lasts is said on the screen by a thread made for it, so
 * that nobody takes the machine as stopped and turns it off: 5 s after it
 * began and every 10 s after that, naming the volume being written.  That
 * thread reads only what is written atomically here, holds no lock and ends
 * by itself.
 */

#include <kern/shutdown-limit.h>
#include <kern/atomic.h>
#include <kern/clock.h>
#include <kern/disk.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/mount.h>
#include <kern/text-display.h>
#include <kern/thread.h>
#include <kern/vm-object.h>
#include <uapi/errno.h>

/* How long a preparation lasts before it is said, and between two times it is said. */
#define SHUTDOWN_NOTICE_FIRST_MS	5000ULL
#define SHUTDOWN_NOTICE_NEXT_MS		10000ULL

/*
 * The parts a kernel may be built without.
 *
 * A kernel without threads measures nothing, one without the page write-back
 * counts no dirty page, and one without the buffer cache no dirty line; every
 * call site tests the symbol first.
 */
extern struct thread *thread_current(void) __attribute__((weak));
extern uint64_t vm_object_mount_dirty_pages(struct mount *) __attribute__((weak));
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
static uint64_t round_ended;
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

static void notice_main(void *argument);
static int notice_current(unsigned round);
static int preparing(void);
static int judge(struct mount *mount);
static int note_progress(struct mount *mount, struct shutdown_limit *limit);

/*
 * Starts measuring the current thread for one preparation.
 */
void
shutdown_limit_begin(
	uint64_t limit_ms)
{
	struct thread *thread;
	uint64_t gap_limit;
	int error;

	/* A kernel without threads is not measured. */
	if (thread_current == NULL)
		return;

	/* Counts what passed since the last try, but no more than one gap may count. */
	gap_limit = kern_ms_to_ticks(SHUTDOWN_LIMIT_GAP_MS);
	round_gap = 0;
	if (round_number != 0)
		round_gap = clock_ticks() - round_ended;
	if (round_gap > gap_limit)
		round_gap = gap_limit;

	/* Numbers this preparation and takes its limit. */
	__atomic_store_n(&round_number, round_number + 1U, __ATOMIC_RELEASE);
	round_limit = limit_ms;

	/* Forgets what an earlier try left uncharged, and watches this thread from here on. */
	pending = 0;
	__atomic_store_n(&watched, thread_current(), __ATOMIC_RELEASE);

	/* Says on the screen if this lasts; without a thread for it, nothing is said. */
	error = kthread_create(notice_main, (void *)(uintptr_t)round_number, SCHED_PRIORITY_DEFAULT, &thread);
	if (error == 0)
		kern_thread_start_detached(thread);
}

/*
 * Ends the measurement once the preparation writes no more.
 */
void
shutdown_limit_end(
	void)
{
	int measured;

	/* Only the measured thread ends it. */
	measured = preparing();
	if (!measured)
		return;

	/* Notes when this try ended, and stops watching. */
	__atomic_store_n(&writing, NULL, __ATOMIC_RELEASE);
	round_ended = clock_ticks();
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
 * Begins one volume's part of a preparation.
 */
void
shutdown_limit_volume(
	struct mount *mount)
{
	struct shutdown_limit *limit;
	const char *disk;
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
	__atomic_store_n(&writing, mount, __ATOMIC_RELEASE);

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
	}
}

/*
 * Takes the result of one file's sync, and tells whether the pass over the
 * volume's files ends here.
 *
 * A volume that fails for the first time ends its pass, so that its other
 * files are tried at the next preparation, after the volumes that take their
 * data; one that failed at the last preparation too goes on to every file.
 * The caller holds none of the file system's locks, as the stop may take them.
 * Reports 0 outside a preparation.
 */
int
shutdown_limit_file(
	struct mount *mount,
	int error)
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
		return 0;
	}

	/* Charges what failed; a volume that has had its time ends its pass. */
	over = judge(mount);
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
	over = judge(mount);
	if (over == JUDGED_GIVEN_UP)
		return 0;

	/* Reports why the volume still holds the shutdown. */
	if (error != 0)
		return error;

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
 * Says on the screen that the disks are still written, from 5 s after the
 * preparation began and every 10 s after that, until it ends.
 */
static void
notice_main(
	void *argument)
{
	struct mount *named;
	unsigned round;
	uint64_t started;
	uint64_t deadline;
	uint64_t now;
	uint64_t seconds;
	int current;
	int revealed;

	/* The preparation this thread was made for, and when it first speaks. */
	round = (unsigned)(uintptr_t)argument;
	started = clock_ticks();
	deadline = started + kern_ms_to_ticks(SHUTDOWN_NOTICE_FIRST_MS);
	revealed = 0;

	/* Speaks at each deadline while the preparation runs. */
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

		/* Names the volume being written, if one is. */
		seconds = kern_ticks_to_ms(clock_ticks() - started) / 1000U;
		named = __atomic_load_n(&writing, __ATOMIC_ACQUIRE);
		if (named != NULL) {
			kern_logf("shutdown: still writing %s (%s) after %llu s; do not turn the power off\n",
				  writing_path,
				  writing_disk,
				  (unsigned long long)seconds);
		} else {
			kern_logf("shutdown: still writing the disks out after %llu s; do not turn the power off\n",
				  (unsigned long long)seconds);
		}

		/* The next line is counted from now, so that late ones do not come at once. */
		deadline = clock_ticks() + kern_ms_to_ticks(SHUTDOWN_NOTICE_NEXT_MS);
	}
}

/* Tells whether the preparation a notice was made for still runs. */
static int
notice_current(
	unsigned round)
{
	struct thread *thread;
	unsigned latest;

	/* No preparation runs. */
	thread = __atomic_load_n(&watched, __ATOMIC_ACQUIRE);
	if (thread == NULL)
		return 0;

	/* A later one runs, which has a notice of its own. */
	latest = __atomic_load_n(&round_number, __ATOMIC_ACQUIRE);
	if (latest != round)
		return 0;

	/* Succeeded: it still runs. */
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
 * Charges a volume what failed since the last look.  Past its time, it starts
 * again with a volume that advanced in this preparation, and gives up one that
 * did not.
 */
static int
judge(
	struct mount *mount)
{
	struct shutdown_limit *limit;
	uint64_t allowed;
	int advanced;

	/* A volume given up keeps the time it was given up with. */
	limit = &mount->m_shutdown;
	if (limit->gave_up) {
		pending = 0;
		return JUDGED_GIVEN_UP;
	}

	/* Charges what failed since the last look. */
	limit->failing += pending;
	pending = 0;

	/* A volume within its time still holds the shutdown. */
	allowed = kern_ms_to_ticks(round_limit);
	if (limit->failing + limit->waiting < allowed)
		return 0;

	/* Counts what is left again before it gives up; a volume that wrote on waits for nothing more. */
	advanced = note_progress(mount, limit);
	if (advanced) {
		limit->failing = 0;
		return JUDGED_REST;
	}

	/* Notes the pages that are still to be written. */
	if (vm_object_mount_dirty_pages != NULL)
		limit->dirty_left = vm_object_mount_dirty_pages(mount);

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

	/* What it gave up is still not written. */
	left = atomic_u64_load_acquire(&mount->m_pages_dropped) - limit->dropped_before;
	if (vm_object_mount_dirty_pages != NULL)
		left += vm_object_mount_dirty_pages(mount);

	/* The lines of the buffer cache still to be written. */
	lines = 0;
	if (buf_dirty_lines != NULL && mount->m_disk != NULL)
		lines = buf_dirty_lines(mount->m_disk);

	/* The first failure only notes what is left; there is nothing to compare it with. */
	if (limit->failed == 0) {
		limit->least = left;
		limit->least_lines = lines;
		return 0;
	}

	/* Fewer pages than ever before, or fewer lines since: it advanced in this preparation. */
	if (left < limit->least || lines < limit->least_lines) {
		if (left < limit->least)
			limit->least = left;
		limit->least_lines = lines;
		limit->advanced = round_number;
	}
	if (limit->advanced != round_number)
		return 0;

	/* Succeeded: it advanced, and waits for nothing. */
	limit->waiting = 0;
	return 1;
}

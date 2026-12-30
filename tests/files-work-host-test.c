/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests Files' pool of threads (userland/desktop/files/work.c): the waits,
 * the limits by mount and in all, the order of the queue, the dropping of
 * jobs in each state, the wake, the closing with a job still running, and
 * what happens when a thread or memory cannot be had.
 *
 * A job stops at a gate that the test opens, so nothing here depends on how
 * long anything takes.  pthread_create, calloc and strdup are wrapped to fail
 * when a case says so.
 */

#include "work.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* How long a wait that must succeed may take, and how long one that must not succeed is watched. */
#define LONG_MS		10000U
#define SHORT_MS	50U

/* How many jobs one case may have. */
#define JOBS		32

/*
 * What one job of a case does and what was seen of it; the gate's lock
 * protects all of it.  Records are not freed: release only counts.
 */
struct job_record {
	int opened;
	int started;
	int finished;
	int released;
	int saw_dropped;
	int tells;
	int shared;
};

/* The gate: the lock and the condition every job and the test wait on. */
static pthread_mutex_t gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_changed = PTHREAD_COND_INITIALIZER;

/* How often wake was called; under the gate's lock. */
static int gate_wakes;

/* Whether the jobs started next call tell; set by the test's thread alone. */
static int gate_tells;

/* The process's threads before any pool; every closed pool comes back to it. */
static int base_threads;

/* When set, the next calls of the wrapped functions fail. */
static int fail_thread;
static int fail_calloc;
static int fail_strdup;

/* How many checks failed. */
static int failures;

int __real_pthread_create(pthread_t *thread, const pthread_attr_t *attributes, void *(*start)(void *), void *argument);
int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attributes, void *(*start)(void *), void *argument);
void *__real_calloc(size_t count, size_t size);
void *__wrap_calloc(size_t count, size_t size);
char *__real_strdup(const char *text);
char *__wrap_strdup(const char *text);

static void check(int holds, const char *what);
static void job_run(struct fm_work *work, void *record);
static void job_release(void *record);
static void job_wake(void *context);
static struct fm_work *job_start(struct fm_work_pool *pool, const char *mount, int first, struct job_record *record);
static void job_open(struct job_record *record);
static void jobs_open(struct job_record *records, int count);
static int field_reaches(const int *field, int value, unsigned milliseconds);
static int field_now(const int *field);
static int started_among(const struct job_record *records, int count);
static int threads_now(void);
static int threads_settle(int expected);
static void *nothing(void *argument);
static void pause_milliseconds(unsigned milliseconds);
static void case_waits(void);
static void case_one_mount(void);
static void case_mounts_and_all(void);
static void case_first(void);
static void case_drop(void);
static void case_wake(void);
static void case_close(void);
static void case_failures(void);
static void case_idle(void);

/* Runs every case; the last line is PASS or FAIL. */
int
main(
	void)
{
	pthread_t warm;
	int error;

	/* A thread made and joined first, so that any thread of the sanitizer is already there. */
	error = __real_pthread_create(&warm, NULL, nothing, NULL);
	if (error != 0)
		return 2;
	(void)pthread_join(warm, NULL);

	/* The threads there are without a pool. */
	base_threads = threads_now();

	/* Each case; the threads of its pool have ended before the next. */
	case_waits();
	check(threads_settle(base_threads), "the threads of a closed pool end");
	case_one_mount();
	check(threads_settle(base_threads), "the threads of a closed pool end");
	case_mounts_and_all();
	check(threads_settle(base_threads), "the threads of a closed pool end");
	case_first();
	check(threads_settle(base_threads), "the threads of a closed pool end");
	case_drop();
	check(threads_settle(base_threads), "the threads of a closed pool end");
	case_wake();
	check(threads_settle(base_threads), "the threads of a closed pool end");
	case_close();
	check(threads_settle(base_threads), "the threads of a closed pool end");
	case_failures();
	check(threads_settle(base_threads), "the threads of a closed pool end");
	case_idle();

	/* The outcome. */
	if (failures != 0) {
		printf("files-work: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("files-work: PASS\n");
	return 0;
}

/* Fails to make a thread when a case says so, else makes it. */
int
__wrap_pthread_create(
	pthread_t *thread,
	const pthread_attr_t *attributes,
	void *(*start)(void *),
	void *argument)
{
	int error;

	/* The failure the case asked for. */
	if (fail_thread != 0)
		return EAGAIN;

	/* The real thread. */
	error = __real_pthread_create(thread, attributes, start, argument);
	return error;
}

/* Fails to give memory when a case says so, else gives it. */
void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	void *memory;

	/* The failure the case asked for. */
	if (fail_calloc != 0)
		return NULL;

	/* The real memory. */
	memory = __real_calloc(count, size);
	return memory;
}

/* Fails to copy a text when a case says so, else copies it. */
char *
__wrap_strdup(
	const char *text)
{
	char *copy;

	/* The failure the case asked for. */
	if (fail_strdup != 0)
		return NULL;

	/* The real copy. */
	copy = __real_strdup(text);
	return copy;
}

/* Counts and names a check that does not hold. */
static void
check(
	int holds,
	const char *what)
{
	/* One that holds says nothing. */
	if (holds)
		return;

	/* The check that failed. */
	printf("not so: %s\n", what);
	failures++;
}

/*
 * A job: shares a value under the pool's lock, says it started, waits for
 * its gate, looks whether it was dropped and says it finished.  One that
 * tells calls tell before and after its gate.
 */
static void
job_run(
	struct fm_work *work,
	void *record)
{
	struct job_record *job;
	int dropped;

	/* Leaves a value for the window to read between lock and unlock. */
	job = record;
	fm_work_lock(work);

	job->shared = 1;

	fm_work_unlock(work);

	/* What is ready so far is told. */
	if (job->tells != 0)
		fm_work_tell(work);

	/* Says it started. */
	pthread_mutex_lock(&gate_lock);

	job->started = 1;
	pthread_cond_broadcast(&gate_changed);

	/* Waits until the test opens the gate. */
	while (job->opened == 0)
		pthread_cond_wait(&gate_changed, &gate_lock);

	pthread_mutex_unlock(&gate_lock);

	/* Tells again after the gate. */
	if (job->tells != 0)
		fm_work_tell(work);

	/* Looks whether the window gave the job up. */
	dropped = fm_work_dropped(work);

	/* Says what it saw and that it finished. */
	pthread_mutex_lock(&gate_lock);

	job->saw_dropped = dropped;
	job->finished = 1;
	pthread_cond_broadcast(&gate_changed);

	pthread_mutex_unlock(&gate_lock);
}

/* Counts that a job's record was let go. */
static void
job_release(
	void *record)
{
	struct job_record *job;

	/* One more release. */
	job = record;
	pthread_mutex_lock(&gate_lock);

	job->released++;
	pthread_cond_broadcast(&gate_changed);

	pthread_mutex_unlock(&gate_lock);
}

/* Counts a wake. */
static void
job_wake(
	void *context)
{
	/* The context is the count. */
	pthread_mutex_lock(&gate_lock);

	(*(int *)context)++;
	pthread_cond_broadcast(&gate_changed);

	pthread_mutex_unlock(&gate_lock);
}

/* Starts a job of a case on a cleared record. */
static struct fm_work *
job_start(
	struct fm_work_pool *pool,
	const char *mount,
	int first,
	struct job_record *record)
{
	struct fm_work *work;

	/* The record starts empty. */
	pthread_mutex_lock(&gate_lock);

	memset(record, 0, sizeof(*record));
	record->tells = gate_tells;

	pthread_mutex_unlock(&gate_lock);

	/* The job. */
	work = fm_work_start(pool, mount, first, job_run, job_release, record);
	return work;
}

/* Opens one job's gate. */
static void
job_open(
	struct job_record *record)
{
	/* Opens it and tells whoever waits. */
	pthread_mutex_lock(&gate_lock);

	record->opened = 1;
	pthread_cond_broadcast(&gate_changed);

	pthread_mutex_unlock(&gate_lock);
}

/* Opens the gates of the first count records. */
static void
jobs_open(
	struct job_record *records,
	int count)
{
	int index;

	/* Each gate. */
	for (index = 0; index < count; index++)
		job_open(&records[index]);
}

/* Waits until a field reaches a value; reports whether it did in time. */
static int
field_reaches(
	const int *field,
	int value,
	unsigned milliseconds)
{
	struct timespec until;
	int reached;
	int error;

	/* The time to give up at. */
	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += (time_t)(milliseconds / 1000U);
	until.tv_nsec += (long)(milliseconds % 1000U) * 1000000L;
	if (until.tv_nsec >= 1000000000L) {
		until.tv_sec++;
		until.tv_nsec -= 1000000000L;
	}

	/* Waits for the gate to change until the field is there or the time is over. */
	pthread_mutex_lock(&gate_lock);

	error = 0;
	while (*field < value && error != ETIMEDOUT)
		error = pthread_cond_timedwait(&gate_changed, &gate_lock, &until);
	reached = *field >= value;

	pthread_mutex_unlock(&gate_lock);

	/* Reports whether it got there. */
	return reached;
}

/* Reads a field under the gate's lock. */
static int
field_now(
	const int *field)
{
	int value;

	/* A copy taken under the lock. */
	pthread_mutex_lock(&gate_lock);

	value = *field;

	pthread_mutex_unlock(&gate_lock);

	/* Reports it. */
	return value;
}

/* Counts the jobs of a set that have started. */
static int
started_among(
	const struct job_record *records,
	int count)
{
	int started;
	int index;

	/* Each record. */
	pthread_mutex_lock(&gate_lock);

	started = 0;
	for (index = 0; index < count; index++)
		started += records[index].started;

	pthread_mutex_unlock(&gate_lock);

	/* Reports the count. */
	return started;
}

/* Counts the process's threads. */
static int
threads_now(void)
{
	struct dirent *item;
	DIR *tasks;
	int count;

	/* One entry for each thread. */
	tasks = opendir("/proc/self/task");
	if (tasks == NULL)
		return -1;
	count = 0;
	for (;;) {
		item = readdir(tasks);
		if (item == NULL)
			break;
		if (item->d_name[0] != '.')
			count++;
	}
	closedir(tasks);

	/* Reports the count. */
	return count;
}

/* Waits for the thread count to come to a value, at most LONG_MS; reports whether it did. */
static int
threads_settle(
	int expected)
{
	int count;
	unsigned waited;

	/* Looks again every 10 ms. */
	for (waited = 0U; waited < LONG_MS; waited += 10U) {
		count = threads_now();
		if (count == expected)
			return 1;
		pause_milliseconds(10U);
	}

	/* It did not. */
	return 0;
}

/* A thread that does nothing. */
static void *
nothing(
	void *argument)
{
	(void)argument;

	/* Nothing to give back. */
	return NULL;
}

/* Sleeps. */
static void
pause_milliseconds(
	unsigned milliseconds)
{
	struct timespec time;

	/* The time to sleep. */
	time.tv_sec = (time_t)(milliseconds / 1000U);
	time.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
	(void)nanosleep(&time, NULL);
}

/* A job that is waited for: not done in time, done once let go; a wait of no time only looks. */
static void
case_waits(void)
{
	struct job_record record;
	struct fm_work_pool *pool;
	struct fm_work *work;
	void *kept;
	int done;

	/* A pool and a job that stops at its gate. */
	pool = fm_work_open();
	check(pool != NULL, "a pool is made");
	work = job_start(pool, "", 0, &record);
	check(work != NULL, "a job is started");
	done = fm_work_wait(work, 0U);
	check(done == 0, "a wait of no time only looks");
	done = fm_work_wait(work, SHORT_MS);
	check(done == 0, "a wait that runs out reports 0");
	check(field_now(&record.finished) == 0, "the job goes on after the wait ran out");

	/* The gate opens and the job ends. */
	job_open(&record);
	done = fm_work_wait(work, LONG_MS);
	check(done == 1, "a finished job reports 1");
	done = fm_work_wait(work, 0U);
	check(done == 1, "a wait of no time on a finished job reports 1");
	kept = fm_work_record(work);
	check(kept == &record, "the job's record is the one given");
	check(field_now(&record.released) == 0, "the record of a done job is not let go yet");

	/* Dropping the done job lets the record go. */
	fm_work_drop(work);
	check(field_now(&record.released) == 1, "a done job dropped is let go at once");
	fm_work_drop(NULL);
	fm_work_close(pool);
	fm_work_close(NULL);
}

/* Five jobs on one mount run two at a time, while the computer's own disks go on. */
static void
case_one_mount(void)
{
	struct job_record records[5];
	struct job_record own;
	struct fm_work *works[5];
	struct fm_work_pool *pool;
	struct fm_work *work;
	int index;
	int done;
	int reached;

	/* Five jobs of one mount. */
	pool = fm_work_open();
	for (index = 0; index < 5; index++)
		works[index] = job_start(pool, "/net/a", 0, &records[index]);

	/* Two start, and no more. */
	reached = field_reaches(&records[0].started, 1, LONG_MS);
	check(reached == 1, "the first job of a mount starts");
	reached = field_reaches(&records[1].started, 1, LONG_MS);
	check(reached == 1, "the second job of a mount starts");

	/* A job of the computer's own disks runs at once. */
	work = job_start(pool, "", 0, &own);
	job_open(&own);
	done = fm_work_wait(work, LONG_MS);
	check(done == 1, "a job on no mount runs while a mount is full");
	fm_work_drop(work);
	pause_milliseconds(SHORT_MS);
	check(started_among(records, 5) == 2, "a mount has two jobs at once");

	/* One ends and the third starts. */
	job_open(&records[0]);
	reached = field_reaches(&records[2].started, 1, LONG_MS);
	check(reached == 1, "the third job starts when one ends");
	pause_milliseconds(SHORT_MS);
	check(started_among(records, 5) == 3, "only one more starts");

	/* The rest. */
	jobs_open(records, 5);
	for (index = 0; index < 5; index++) {
		done = fm_work_wait(works[index], LONG_MS);
		check(done == 1, "every job of the mount ends");
		fm_work_drop(works[index]);
	}
	fm_work_close(pool);
}

/* Six jobs on mounts at once, eight in all; more wait. */
static void
case_mounts_and_all(void)
{
	static const char *const mounts[7] = { "/m1", "/m1", "/m2", "/m2", "/m3", "/m3", "/m4" };
	struct job_record records[JOBS];
	struct fm_work *works[JOBS];
	struct fm_work_pool *pool;
	int index;
	int done;
	int reached;

	/* Six jobs on three mounts, then a seventh on another. */
	pool = fm_work_open();
	for (index = 0; index < 7; index++)
		works[index] = job_start(pool, mounts[index], 0, &records[index]);
	for (index = 0; index < 6; index++) {
		reached = field_reaches(&records[index].started, 1, LONG_MS);
		check(reached == 1, "six jobs on mounts start");
	}

	/* Two jobs of the own disks run beside them, which makes eight. */
	for (index = 7; index < 9; index++)
		works[index] = job_start(pool, "", 0, &records[index]);
	for (index = 7; index < 9; index++) {
		reached = field_reaches(&records[index].started, 1, LONG_MS);
		check(reached == 1, "a job on no mount runs beside six on mounts");
	}

	/* A ninth waits, and so does the mount job. */
	works[9] = job_start(pool, "", 0, &records[9]);
	pause_milliseconds(SHORT_MS);
	check(field_now(&records[6].started) == 0, "a seventh job on mounts waits");
	check(field_now(&records[9].started) == 0, "a ninth job waits");

	/* A job of the own disks ends: the ninth takes its place. */
	job_open(&records[7]);
	reached = field_reaches(&records[9].started, 1, LONG_MS);
	check(reached == 1, "the ninth job starts when one ends");
	check(field_now(&records[6].started) == 0, "the seventh mount job still waits");

	/* A mount job ends: the waiting mount job takes its place. */
	job_open(&records[0]);
	reached = field_reaches(&records[6].started, 1, LONG_MS);
	check(reached == 1, "the seventh job on mounts starts when one ends");

	/* The rest. */
	jobs_open(records, 10);
	for (index = 0; index < 10; index++) {
		done = fm_work_wait(works[index], LONG_MS);
		check(done == 1, "every job ends");
		fm_work_drop(works[index]);
	}
	fm_work_close(pool);
}

/* A job marked first goes to the head of the queue. */
static void
case_first(void)
{
	struct job_record records[JOBS];
	struct fm_work *works[JOBS];
	struct fm_work_pool *pool;
	int index;
	int done;
	int reached;

	/* Eight running jobs fill the pool; then a late job and one marked first. */
	pool = fm_work_open();
	for (index = 0; index < 8; index++)
		works[index] = job_start(pool, "", 0, &records[index]);
	for (index = 0; index < 8; index++) {
		reached = field_reaches(&records[index].started, 1, LONG_MS);
		check(reached == 1, "eight jobs run");
	}
	works[8] = job_start(pool, "", 0, &records[8]);
	works[9] = job_start(pool, "", 1, &records[9]);

	/* One ends: the one marked first is taken. */
	job_open(&records[0]);
	reached = field_reaches(&records[9].started, 1, LONG_MS);
	check(reached == 1, "the job marked first runs next");
	check(field_now(&records[8].started) == 0, "the job before it still waits");

	/* The rest. */
	jobs_open(records, 10);
	for (index = 0; index < 10; index++) {
		done = fm_work_wait(works[index], LONG_MS);
		check(done == 1, "every job ends");
		fm_work_drop(works[index]);
	}
	fm_work_close(pool);
}

/* Dropping a queued, a running and a done job. */
static void
case_drop(void)
{
	struct job_record records[4];
	struct fm_work *works[4];
	struct fm_work_pool *pool;
	int reached;

	/* Two running jobs of one mount and one waiting. */
	pool = fm_work_open();
	works[0] = job_start(pool, "/d", 0, &records[0]);
	works[1] = job_start(pool, "/d", 0, &records[1]);
	reached = field_reaches(&records[1].started, 1, LONG_MS);
	check(reached == 1, "the second job runs");
	works[2] = job_start(pool, "/d", 0, &records[2]);

	/* The waiting one never runs, and its record goes at once. */
	fm_work_drop(works[2]);
	check(field_now(&records[2].released) == 1, "a queued job dropped is let go at once");

	/* The running one is left to end: the drop returns, the job learns it, the record goes. */
	fm_work_drop(works[0]);
	check(field_now(&records[0].released) == 0, "a running job dropped keeps its record while it runs");
	job_open(&records[0]);
	reached = field_reaches(&records[0].released, 1, LONG_MS);
	check(reached == 1, "a running job dropped is let go when it ends");
	check(field_now(&records[0].saw_dropped) == 1, "a running job dropped learns it");
	check(field_now(&records[2].started) == 0, "a queued job dropped never runs");

	/* The other is not dropped. */
	job_open(&records[1]);
	reached = fm_work_wait(works[1], LONG_MS);
	check(reached == 1, "the job not dropped ends");
	check(field_now(&records[1].saw_dropped) == 0, "a job not dropped is told so");
	fm_work_drop(works[1]);
	fm_work_close(pool);
}

/* The wake is called for what a job tells and for its end, and not once it was dropped. */
static void
case_wake(void)
{
	struct job_record records[2];
	struct fm_work *works[2];
	struct fm_work_pool *pool;
	int reached;
	int done;

	/* Two telling jobs: each wakes once before its gate. */
	pool = fm_work_open();
	pthread_mutex_lock(&gate_lock);
	gate_wakes = 0;
	pthread_mutex_unlock(&gate_lock);
	fm_work_set_wake(pool, job_wake, &gate_wakes);
	gate_tells = 1;
	works[0] = job_start(pool, "", 0, &records[0]);
	works[1] = job_start(pool, "", 0, &records[1]);
	gate_tells = 0;
	reached = field_reaches(&records[0].started, 1, LONG_MS);
	check(reached == 1, "the first job runs");
	reached = field_reaches(&records[1].started, 1, LONG_MS);
	check(reached == 1, "the second job runs");
	check(field_now(&gate_wakes) == 2, "a tell wakes");

	/* The window reads a running job's record under the lock. */
	fm_work_lock(works[0]);
	check(records[0].shared == 1, "a running job's record is read under the lock");
	fm_work_unlock(works[0]);

	/* The first ends: one tell and one wake for its end. */
	job_open(&records[0]);
	done = fm_work_wait(works[0], LONG_MS);
	check(done == 1, "the first job ends");
	reached = field_reaches(&gate_wakes, 4, LONG_MS);
	check(reached == 1, "a finished job wakes");

	/* The dropped one does not wake, when it tells or when it ends. */
	fm_work_drop(works[1]);
	job_open(&records[1]);
	reached = field_reaches(&records[1].released, 1, LONG_MS);
	check(reached == 1, "the dropped job is let go");
	check(field_now(&gate_wakes) == 4, "a dropped job does not wake");
	fm_work_drop(works[0]);
	fm_work_close(pool);
}

/* Closing with a job still running returns at once; the job ends without waking. */
static void
case_close(void)
{
	struct job_record record;
	struct fm_work_pool *pool;
	struct fm_work *work;
	int reached;

	/* A running job given up, then the pool. */
	pool = fm_work_open();
	pthread_mutex_lock(&gate_lock);
	gate_wakes = 0;
	pthread_mutex_unlock(&gate_lock);
	fm_work_set_wake(pool, job_wake, &gate_wakes);
	work = job_start(pool, "/c", 0, &record);
	reached = field_reaches(&record.started, 1, LONG_MS);
	check(reached == 1, "the job runs");
	fm_work_drop(work);
	fm_work_close(pool);
	check(field_now(&record.released) == 0, "closing does not wait for a running job");

	/* The job ends later: nobody is woken, the record and the pool go. */
	job_open(&record);
	reached = field_reaches(&record.released, 1, LONG_MS);
	check(reached == 1, "the job's record is let go after the close");
	check(field_now(&gate_wakes) == 0, "no wake after the close");
	reached = threads_settle(base_threads);
	check(reached == 1, "the last thread ends after the close");
}

/* No thread: the job runs where it is started.  No memory: NULL, the record let go. */
static void
case_failures(void)
{
	struct job_record record;
	struct fm_work_pool *pool;
	struct fm_work *work;
	int done;

	/* No pool without memory. */
	fail_calloc = 1;
	pool = fm_work_open();
	fail_calloc = 0;
	check(pool == NULL, "no pool without memory");

	/* A job whose thread cannot be made runs at once. */
	pool = fm_work_open();
	pthread_mutex_lock(&gate_lock);
	gate_wakes = 0;
	pthread_mutex_unlock(&gate_lock);
	fm_work_set_wake(pool, job_wake, &gate_wakes);
	memset(&record, 0, sizeof(record));
	record.opened = 1;
	fail_thread = 1;
	work = fm_work_start(pool, "/f", 0, job_run, job_release, &record);
	fail_thread = 0;
	check(work != NULL, "a job without a thread is still given");
	check(record.finished == 1, "a job without a thread runs where it starts");
	done = fm_work_wait(work, 0U);
	check(done == 1, "it is done");
	check(field_now(&gate_wakes) == 1, "it wakes");
	fm_work_drop(work);
	check(record.released == 1, "its record goes with the drop");

	/* No memory for the job or for the mount's name. */
	memset(&record, 0, sizeof(record));
	fail_calloc = 1;
	work = fm_work_start(pool, "/f", 0, job_run, job_release, &record);
	fail_calloc = 0;
	check(work == NULL && record.released == 1, "no memory for the job: NULL, the record let go");
	memset(&record, 0, sizeof(record));
	fail_strdup = 1;
	work = fm_work_start(pool, "/f", 0, job_run, job_release, &record);
	fail_strdup = 0;
	check(work == NULL && record.released == 1, "no memory for the mount: NULL, the record let go");
	fm_work_close(pool);
}

/* One thread is left after all the work, and it takes the next jobs. */
static void
case_idle(void)
{
	struct job_record records[4];
	struct fm_work *works[4];
	struct fm_work_pool *pool;
	int index;
	int done;
	int reached;

	/* Four jobs at once make four threads. */
	pool = fm_work_open();
	for (index = 0; index < 4; index++)
		works[index] = job_start(pool, "", 0, &records[index]);
	for (index = 0; index < 4; index++) {
		reached = field_reaches(&records[index].started, 1, LONG_MS);
		check(reached == 1, "four jobs run at once");
	}

	/* All end: one thread stays. */
	jobs_open(records, 4);
	for (index = 0; index < 4; index++) {
		done = fm_work_wait(works[index], LONG_MS);
		check(done == 1, "each ends");
		fm_work_drop(works[index]);
	}
	reached = threads_settle(base_threads + 1);
	check(reached == 1, "one thread is left");

	/* Two jobs back to back, with one thread waiting, both run at once. */
	works[0] = job_start(pool, "", 0, &records[0]);
	works[1] = job_start(pool, "", 0, &records[1]);
	reached = field_reaches(&records[0].started, 1, LONG_MS);
	check(reached == 1, "the first of two runs");
	reached = field_reaches(&records[1].started, 1, LONG_MS);
	check(reached == 1, "the second of two does not wait for the first");
	jobs_open(records, 2);
	for (index = 0; index < 2; index++) {
		done = fm_work_wait(works[index], LONG_MS);
		check(done == 1, "each ends");
		fm_work_drop(works[index]);
	}
	reached = threads_settle(base_threads + 1);
	check(reached == 1, "one thread is left again");
	fm_work_close(pool);
	reached = threads_settle(base_threads);
	check(reached == 1, "closing lets the last thread go");
}

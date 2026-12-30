/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the workers (work.c) and the keeper of a connection (server.c) against
 * the fake backend.  The times of the keeper are shortened; a wrapper around the
 * fake backend answers the errno a test asks of open, notes when each try was
 * made, and counts the calls under way when the connection is closed.
 *
 * Run through tests/remote-server-host-test.sh.
 */

#include "tests/remote-backend-fake.h"

#include "userland/desktop/remotefiles/server.h"
#include "userland/desktop/remotefiles/work.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The host of every fake server here. */
#define HOST		"fake"

/* The most tries of open one test notes. */
#define TRIES_MOST	64

/* How long a wait for something that must happen may take. */
#define WAIT_MS		5000

/* The failures of this program. */
static int test_failures;

/*
 * What the wrapper of the fake backend is told and notes; wrap_lock guards it.
 */
static pthread_mutex_t wrap_lock = PTHREAD_MUTEX_INITIALIZER;

/* The errno every try answers, 0 to let the fake answer. */
static int wrap_open_error;

/* How many tries of open there were, and when each was made. */
static unsigned wrap_tries;
static int64_t wrap_try_ms[TRIES_MOST];

/* How long a look lingers after the fake answered. */
static atomic_int wrap_linger_ms;

/* The calls of look under way, and the closes that found one. */
static atomic_int wrap_active;
static atomic_int wrap_close_busy;

/* What changed told; phase_lock guards it and phase_wake is broadcast on a change. */
static pthread_mutex_t phase_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t phase_wake;
static enum rf_phase phase_now;
static int phase_error_now;
static unsigned phase_changes;
static enum rf_phase phase_history[64];

/* The wrapper's table. */
static struct rf_backend wrap_backend;

/* One thread that makes one call. */
struct caller {
	struct rf_server *server;
	struct rf_turn turn;
	int64_t timeout_ms;
	int patient;
	pthread_t thread;
	atomic_int entered;
	int enter_error;
	int call_error;
	int64_t finished_ms;
};

/* One job of the work checks. */
struct note_job {
	struct rf_job job;
	struct rf_work *work;
	char name;
	int add_after;
	int added;
};

/* The order jobs ran in; note_lock guards it. */
static pthread_mutex_t note_lock = PTHREAD_MUTEX_INITIALIZER;
static char note_order[32];
static unsigned note_count;

/* Held by a test to keep a job running. */
static atomic_int gate_open;
static atomic_int gate_waiting;

static int64_t now_ms(void);
static void sleep_ms(int ms);
static void expect(const char *what, int good);
static void expect_number(const char *what, long long got, long long want);
static int wrap_open(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, void **server);
static void wrap_close(void *server);
static int wrap_look(void *server, struct rf_call *call, const char *path, int follow, struct rf_info *info);
static int ask_nobody(void *context, const struct rf_question *question, struct rf_answer *answer);
static void note_phase(void *context, enum rf_phase phase, int error, const char *detail);
static void fresh(struct rf_server_options *options);
static struct rf_server *start(const struct rf_server_options *options);
static struct rf_server *start_connected(const struct rf_server_options *options);
static int wait_phase(enum rf_phase phase);
static void set_open_error(int error);
static unsigned tries(void);
static void finish(struct rf_server *server);
static int look_once(struct rf_server *server, int64_t timeout_ms);
static void lose(struct rf_server *server);
static void *caller_main(void *argument);
static void caller_start(struct caller *caller, struct rf_server *server, int64_t timeout_ms, int patient);
static void caller_wait_entered(struct caller *caller);
static void stall_plan(int delay_ms);
static void note_run(struct rf_job *job);
static void *close_main(void *argument);
static void gate_run(struct rf_job *job);
static unsigned ran(void);
static void job_init(struct note_job *note, struct rf_work *work, char name, enum rf_lane lane, void (*run)(struct rf_job *));
static void test_work(void);
static void test_first_failure(void);
static void test_errno_table(void);
static void test_backoff(void);
static void test_grace(void);
static void test_silence(void);
static void test_probe(void);
static void test_timeouts(void);
static void test_cut_and_stop(void);
static void test_stop_during_open(void);
static void test_retry(void);
static void test_retry_connected(void);
static void test_give_up(void);
static int count_threads(void);

/* The asker of every try; nobody answers. */
static const struct rf_asker quiet_asker = { ask_nobody, NULL };

/*
 * Runs every check.
 */
int
main(
	void)
{
	pthread_condattr_t attributes;
	struct rf_server_options options;
	struct rf_server *server;
	int before;
	int after;
	int tried;

	(void)pthread_condattr_init(&attributes);
	(void)pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	(void)pthread_cond_init(&phase_wake, &attributes);
	(void)pthread_condattr_destroy(&attributes);

	wrap_backend = rf_fake_backend;
	wrap_backend.open = wrap_open;
	wrap_backend.close = wrap_close;
	wrap_backend.look = wrap_look;

	test_work();
	test_first_failure();
	test_errno_table();
	test_backoff();
	test_grace();
	test_silence();
	test_probe();
	test_timeouts();
	test_cut_and_stop();
	test_stop_during_open();
	test_retry();
	test_retry_connected();
	test_give_up();

	/* A server that was closed leaves no thread behind. */
	fresh(&options);
	server = start_connected(&options);
	finish(server);
	before = count_threads();
	server = start_connected(&options);
	finish(server);
	after = count_threads();
	for (tried = 0; after > before && tried < 100; tried++) {
		sleep_ms(10);
		after = count_threads();
	}
	expect_number("threads after close", after, before);

	expect_number("closes with a call under way", atomic_load(&wrap_close_busy), 0);

	if (test_failures != 0) {
		printf("server: %d failure(s)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("server: all checks passed\n");
	return 0;
}

/* Reads the monotonic clock in milliseconds. */
static int64_t
now_ms(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Sleeps. */
static void
sleep_ms(
	int ms)
{
	struct timespec time;

	time.tv_sec = ms / 1000;
	time.tv_nsec = (long)(ms % 1000) * 1000000L;
	(void)nanosleep(&time, NULL);
}

/* Records a failure when a condition is not met. */
static void
expect(
	const char *what,
	int good)
{
	if (good == 0) {
		printf("FAIL %s\n", what);
		test_failures++;
	}
}

/* Records a failure when two numbers differ. */
static void
expect_number(
	const char *what,
	long long got,
	long long want)
{
	if (got != want) {
		printf("FAIL %s: got %lld, want %lld\n", what, got, want);
		test_failures++;
	}
}

/* The wrapper's open: notes the try and answers the planned errno. */
static int
wrap_open(
	const struct rf_target *target,
	const struct rf_asker *asker,
	struct rf_call *call,
	void **server)
{
	int error;

	(void)pthread_mutex_lock(&wrap_lock);

	if (wrap_tries < TRIES_MOST)
		wrap_try_ms[wrap_tries] = now_ms();
	wrap_tries++;
	error = wrap_open_error;

	(void)pthread_mutex_unlock(&wrap_lock);

	if (error != 0) {
		(void)snprintf(call->detail, sizeof(call->detail), "planned %d", error);
		return error;
	}

	error = rf_fake_backend.open(target, asker, call, server);

	return error;
}

/* The wrapper's close: no call may be under way. */
static void
wrap_close(
	void *server)
{
	if (atomic_load(&wrap_active) != 0)
		(void)atomic_fetch_add(&wrap_close_busy, 1);

	rf_fake_backend.close(server);
}

/* The wrapper's look: counts the calls under way. */
static int
wrap_look(
	void *server,
	struct rf_call *call,
	const char *path,
	int follow,
	struct rf_info *info)
{
	int error;

	(void)atomic_fetch_add(&wrap_active, 1);
	error = rf_fake_backend.look(server, call, path, follow, info);
	sleep_ms(atomic_load(&wrap_linger_ms));
	(void)atomic_fetch_sub(&wrap_active, 1);

	return error;
}

/* Nobody is there to answer a question. */
static int
ask_nobody(
	void *context,
	const struct rf_question *question,
	struct rf_answer *answer)
{
	(void)context;
	(void)question;
	(void)answer;

	return EAGAIN;
}

/* Notes a change of phase. */
static void
note_phase(
	void *context,
	enum rf_phase phase,
	int error,
	const char *detail)
{
	(void)context;
	(void)detail;

	(void)pthread_mutex_lock(&phase_lock);

	phase_now = phase;
	phase_error_now = error;
	if (phase_changes < 64)
		phase_history[phase_changes] = phase;
	phase_changes++;
	(void)pthread_cond_broadcast(&phase_wake);

	(void)pthread_mutex_unlock(&phase_lock);
}

/* An empty fake server, a clear wrapper and short times. */
static void
fresh(
	struct rf_server_options *options)
{
	rf_fake_reset(HOST);

	(void)pthread_mutex_lock(&wrap_lock);

	wrap_open_error = 0;
	wrap_tries = 0;

	(void)pthread_mutex_unlock(&wrap_lock);

	(void)pthread_mutex_lock(&phase_lock);

	phase_now = RF_PHASE_CONNECTING;
	phase_error_now = 0;
	phase_changes = 0;

	(void)pthread_mutex_unlock(&phase_lock);

	rf_server_defaults(options);
	options->backend = &wrap_backend;
	options->target.host = HOST;
	options->target.user = "";
	options->target.domain = "";
	options->target.place = "";
	options->target.folder = "";
	options->target.key_file = "";
	options->asker = quiet_asker;
	options->changed = note_phase;
	options->open_ms = 5000;
	options->retry_ms = 20;
	options->offline_ms = 700;
	options->grace_ms = 400;
	options->silence_ms = 200;
	options->probe_ms = 300;
	options->wake_ms = 200;
}

/* Opens a server, stopping the program when it cannot be. */
static struct rf_server *
start(
	const struct rf_server_options *options)
{
	struct rf_server *server;
	int error;

	error = rf_server_open(options, &server);
	if (error != 0) {
		printf("FAIL open: %d\n", error);
		exit(1);
	}

	return server;
}

/* Opens a server and waits until it is connected. */
static struct rf_server *
start_connected(
	const struct rf_server_options *options)
{
	struct rf_server *server;
	int reached;

	server = start(options);
	reached = wait_phase(RF_PHASE_CONNECTED);
	expect("connected", reached);

	return server;
}

/* Waits until changed told of a phase; 1 when it did. */
static int
wait_phase(
	enum rf_phase phase)
{
	struct timespec until;
	int64_t end_ms;
	int reached;

	end_ms = now_ms() + WAIT_MS;
	until.tv_sec = (time_t)(end_ms / 1000);
	until.tv_nsec = (long)(end_ms % 1000) * 1000000L;

	(void)pthread_mutex_lock(&phase_lock);

	while (phase_now != phase && now_ms() < end_ms)
		(void)pthread_cond_timedwait(&phase_wake, &phase_lock, &until);
	reached = 0;
	if (phase_now == phase)
		reached = 1;

	(void)pthread_mutex_unlock(&phase_lock);

	return reached;
}

/* Plans the errno of every try from now on. */
static void
set_open_error(
	int error)
{
	(void)pthread_mutex_lock(&wrap_lock);

	wrap_open_error = error;

	(void)pthread_mutex_unlock(&wrap_lock);
}

/* How many tries there were. */
static unsigned
tries(
	void)
{
	unsigned count;

	(void)pthread_mutex_lock(&wrap_lock);

	count = wrap_tries;

	(void)pthread_mutex_unlock(&wrap_lock);

	return count;
}

/* Stops and closes a server. */
static void
finish(
	struct rf_server *server)
{
	rf_server_stop(server);
	rf_server_stop(server);
	rf_server_close(server);
}

/* Makes one look of the top; the enter's errno or the call's. */
static int
look_once(
	struct rf_server *server,
	int64_t timeout_ms)
{
	struct rf_turn turn;
	struct rf_info info;
	int error;

	error = rf_server_enter(server, &turn, timeout_ms, 0, 0);
	if (error != 0)
		return error;

	error = wrap_backend.look(turn.object, &turn.call, "", 1, &info);
	rf_server_leave(server, &turn, error);

	return error;
}

/* Ends the standing connection and lets the server learn it from a call. */
static void
lose(
	struct rf_server *server)
{
	int error;

	rf_fake_cut(HOST);
	error = look_once(server, 1000);
	expect_number("call on a cut connection", error, ENOTCONN);
}

/* Enters, looks and leaves. */
static void *
caller_main(
	void *argument)
{
	struct caller *caller;
	struct rf_info info;

	caller = argument;
	caller->enter_error = rf_server_enter(caller->server, &caller->turn, caller->timeout_ms, 0, caller->patient);
	atomic_store(&caller->entered, 1);
	if (caller->enter_error == 0) {
		caller->call_error = wrap_backend.look(caller->turn.object, &caller->turn.call, "", 1, &info);
		rf_server_leave(caller->server, &caller->turn, caller->call_error);
	}

	caller->finished_ms = now_ms();

	return NULL;
}

/* Starts a caller. */
static void
caller_start(
	struct caller *caller,
	struct rf_server *server,
	int64_t timeout_ms,
	int patient)
{
	memset(caller, 0, sizeof(*caller));
	caller->server = server;
	caller->timeout_ms = timeout_ms;
	caller->patient = patient;
	(void)pthread_create(&caller->thread, NULL, caller_main, caller);
}

/* Waits until a caller has left rf_server_enter. */
static void
caller_wait_entered(
	struct caller *caller)
{
	int64_t end_ms;

	end_ms = now_ms() + WAIT_MS;
	while (atomic_load(&caller->entered) == 0 && now_ms() < end_ms)
		sleep_ms(1);
}

/* Makes the fake server answer after a delay. */
static void
stall_plan(
	int delay_ms)
{
	struct rf_fake_plan plan;

	rf_fake_plain(&plan);
	plan.delay_ms = delay_ms;
	rf_fake_set(HOST, &plan);
}

/* Notes its name. */
static void
note_run(
	struct rf_job *job)
{
	struct note_job *note;

	note = (struct note_job *)job;

	(void)pthread_mutex_lock(&note_lock);

	if (note_count < sizeof(note_order) - 1U)
		note_order[note_count] = note->name;
	note_count++;

	(void)pthread_mutex_unlock(&note_lock);
}

/* Waits at the gate, then notes its name. */
static void
gate_run(
	struct rf_job *job)
{
	struct note_job *note;
	struct note_job again;
	int error;

	note = (struct note_job *)job;
	(void)atomic_fetch_add(&gate_waiting, 1);
	while (atomic_load(&gate_open) == 0)
		sleep_ms(1);

	/* A job added while the work closes is refused. */
	if (note->add_after != 0) {
		memset(&again, 0, sizeof(again));
		again.job.run = note_run;
		again.job.lane = RF_LANE_NAME;
		error = rf_work_add(note->work, &again.job);
		note->added = error;
	}

	note_run(job);
}

/* How many jobs have run. */
static unsigned
ran(
	void)
{
	unsigned count;

	(void)pthread_mutex_lock(&note_lock);

	count = note_count;

	(void)pthread_mutex_unlock(&note_lock);

	return count;
}

/* Fills one job of the work checks. */
static void
job_init(
	struct note_job *note,
	struct rf_work *work,
	char name,
	enum rf_lane lane,
	void (*run)(struct rf_job *))
{
	memset(note, 0, sizeof(*note));
	note->work = work;
	note->name = name;
	note->job.run = run;
	note->job.lane = lane;
}

/* Closes a work from another thread. */
static void *
close_main(
	void *argument)
{
	rf_work_close(argument);

	return NULL;
}

/* The lanes, the order, the end and the refusals of the work. */
static void
test_work(
	void)
{
	struct rf_work *work;
	struct note_job gate;
	struct note_job second;
	struct note_job name;
	struct note_job bulk;
	struct note_job other;
	pthread_t closer;
	int error;
	int tried;

	error = rf_work_open(0, 0, &work);
	expect_number("work of no thread", error, EINVAL);
	error = rf_work_open(2, 2, &work);
	expect_number("work of no long thread", error, EINVAL);

	/* One thread: a short job goes before a long one queued earlier. */
	atomic_store(&gate_open, 0);
	atomic_store(&gate_waiting, 0);
	note_count = 0;
	memset(note_order, 0, sizeof(note_order));
	error = rf_work_open(1, 0, &work);
	expect_number("work open", error, 0);
	job_init(&gate, work, 'g', RF_LANE_BULK, gate_run);
	job_init(&bulk, work, 'b', RF_LANE_BULK, note_run);
	job_init(&name, work, 'n', RF_LANE_NAME, note_run);
	(void)rf_work_add(work, &gate.job);
	while (atomic_load(&gate_waiting) == 0)
		sleep_ms(1);
	(void)rf_work_add(work, &bulk.job);
	(void)rf_work_add(work, &name.job);
	atomic_store(&gate_open, 1);
	for (tried = 0; ran() < 3 && tried < 1000; tried++)
		sleep_ms(1);
	expect("short lane first", strcmp(note_order, "gnb") == 0);
	rf_work_close(work);

	/* Three threads, two for names: a second long job waits while names still run. */
	atomic_store(&gate_open, 0);
	atomic_store(&gate_waiting, 0);
	note_count = 0;
	memset(note_order, 0, sizeof(note_order));
	error = rf_work_open(3, 2, &work);
	expect_number("work open", error, 0);
	job_init(&gate, work, 'g', RF_LANE_BULK, gate_run);
	job_init(&second, work, 's', RF_LANE_BULK, gate_run);
	job_init(&name, work, 'n', RF_LANE_NAME, note_run);
	job_init(&other, work, 'm', RF_LANE_NAME, note_run);
	(void)rf_work_add(work, &gate.job);
	(void)rf_work_add(work, &second.job);
	(void)rf_work_add(work, &name.job);
	(void)rf_work_add(work, &other.job);
	for (tried = 0; ran() < 2 && tried < 1000; tried++)
		sleep_ms(1);
	sleep_ms(30);
	expect_number("names run beside a long job", ran(), 2);
	expect_number("one long job at a time", atomic_load(&gate_waiting), 1);
	atomic_store(&gate_open, 1);
	for (tried = 0; ran() < 4 && tried < 1000; tried++)
		sleep_ms(1);
	expect_number("all ran", ran(), 4);
	rf_work_close(work);

	/* Closing runs what waits, and a job added meanwhile is refused. */
	atomic_store(&gate_open, 0);
	atomic_store(&gate_waiting, 0);
	note_count = 0;
	error = rf_work_open(1, 0, &work);
	expect_number("work open", error, 0);
	job_init(&gate, work, 'g', RF_LANE_BULK, gate_run);
	gate.add_after = 1;
	job_init(&bulk, work, 'b', RF_LANE_BULK, note_run);
	(void)rf_work_add(work, &gate.job);
	while (atomic_load(&gate_waiting) == 0)
		sleep_ms(1);
	(void)rf_work_add(work, &bulk.job);
	(void)pthread_create(&closer, NULL, close_main, work);
	sleep_ms(50);
	atomic_store(&gate_open, 1);
	(void)pthread_join(closer, NULL);
	expect_number("waiting jobs ran at close", ran(), 2);
	expect_number("add while closing", gate.added, ECANCELED);
}

/* The first failure is offline at once, and the next try connects. */
static void
test_first_failure(
	void)
{
	struct rf_server_options options;
	struct rf_server *server;
	struct rf_abilities abilities;
	enum rf_phase first;
	int reached;
	int error;

	fresh(&options);
	set_open_error(ECONNREFUSED);
	server = start(&options);
	reached = wait_phase(RF_PHASE_OFFLINE);
	expect("first failure is offline", reached);

	(void)pthread_mutex_lock(&phase_lock);

	first = phase_history[0];

	(void)pthread_mutex_unlock(&phase_lock);

	expect_number("first change", first, RF_PHASE_OFFLINE);
	error = rf_server_abilities(server, &abilities);
	expect_number("abilities before the first connection", error, ENOTCONN);
	set_open_error(0);
	reached = wait_phase(RF_PHASE_CONNECTED);
	expect("connects after a failure", reached);
	expect_number("phase", rf_server_phase(server), RF_PHASE_CONNECTED);
	error = rf_server_abilities(server, &abilities);
	expect_number("abilities when connected", error, 0);
	finish(server);
}

/* Every errno of open goes where the table says. */
static void
test_errno_table(
	void)
{
	static const int refused[] = { EPERM, EPROTONOSUPPORT, ENOENT, ENOTDIR, EACCES, EINVAL, EOPNOTSUPP, ECANCELED };
	static const int retried[] = { ETIMEDOUT, ECONNREFUSED, EHOSTUNREACH, ENETUNREACH, EADDRNOTAVAIL, ENOTCONN, EIO };
	struct rf_server_options options;
	struct rf_server *server;
	size_t index;
	int reached;
	char what[64];

	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		fresh(&options);
		set_open_error(refused[index]);
		server = start(&options);
		reached = wait_phase(RF_PHASE_FAILED);
		(void)snprintf(what, sizeof(what), "errno %d fails", refused[index]);
		expect(what, reached);
		sleep_ms(100);
		(void)snprintf(what, sizeof(what), "errno %d is not retried", refused[index]);
		expect_number(what, tries(), 1);
		finish(server);
	}

	fresh(&options);
	set_open_error(EAGAIN);
	server = start(&options);
	reached = wait_phase(RF_PHASE_QUESTION);
	expect("EAGAIN asks", reached);
	sleep_ms(100);
	expect_number("EAGAIN is not retried", tries(), 1);
	finish(server);

	for (index = 0; index < sizeof(retried) / sizeof(retried[0]); index++) {
		fresh(&options);
		set_open_error(retried[index]);
		server = start(&options);
		reached = wait_phase(RF_PHASE_OFFLINE);
		(void)snprintf(what, sizeof(what), "errno %d is offline", retried[index]);
		expect(what, reached);
		sleep_ms(150);
		(void)snprintf(what, sizeof(what), "errno %d is retried", retried[index]);
		expect(what, tries() >= 3);
		finish(server);
	}
}

/* The waits between tries double up to thirty times the first. */
static void
test_backoff(
	void)
{
	static const int waits[] = { 10, 20, 40, 80, 160, 300, 300 };
	struct rf_server_options options;
	struct rf_server *server;
	size_t index;
	int64_t gap_ms;
	int64_t end_ms;
	char what[64];

	fresh(&options);
	options.retry_ms = 10;
	set_open_error(ECONNREFUSED);
	server = start(&options);
	end_ms = now_ms() + 10000;
	while (tries() < 8 && now_ms() < end_ms)
		sleep_ms(5);
	expect("eight tries", tries() >= 8);
	rf_server_stop(server);
	rf_server_close(server);

	(void)pthread_mutex_lock(&wrap_lock);

	for (index = 0; index < 7 && index + 1 < wrap_tries; index++) {
		gap_ms = wrap_try_ms[index + 1] - wrap_try_ms[index];
		(void)snprintf(what, sizeof(what), "wait %u is %lld ms", (unsigned)index, (long long)gap_ms);
		expect(what, gap_ms >= waits[index] - 1 && gap_ms < waits[index] + 150);
	}

	(void)pthread_mutex_unlock(&wrap_lock);
}

/* The grace keeps a call waiting; after it, and after a long loss, it fails at once. */
static void
test_grace(
	void)
{
	struct rf_server_options options;
	struct rf_server *server;
	struct rf_abilities abilities;
	struct caller caller;
	struct rf_turn turn;
	int64_t started_ms;
	int64_t took_ms;
	unsigned tried;
	int connected;
	int reached;
	int error;
	int index;

	fresh(&options);
	server = start_connected(&options);

	/* The reconnection succeeds within the grace. */
	set_open_error(ECONNREFUSED);
	lose(server);
	caller_start(&caller, server, 5000, 0);
	sleep_ms(100);
	expect_number("waits during the grace", atomic_load(&caller.entered), 0);
	error = rf_server_ready(server, &connected);
	expect_number("ready during the grace", error, 0);
	expect_number("not connected during the grace", connected, 0);
	error = rf_server_abilities(server, &abilities);
	expect_number("abilities kept after a loss", error, 0);
	set_open_error(0);
	(void)pthread_join(caller.thread, NULL);
	expect_number("enter during the grace", caller.enter_error, 0);
	expect_number("the call after it", caller.call_error, 0);

	/* A call's own time ends first. */
	reached = wait_phase(RF_PHASE_CONNECTED);
	expect("connected again", reached);
	set_open_error(ECONNREFUSED);
	lose(server);
	started_ms = now_ms();
	error = rf_server_enter(server, &turn, 50, 0, 0);
	took_ms = now_ms() - started_ms;
	expect_number("own time in the grace", error, ETIMEDOUT);
	expect("own time waited", took_ms >= 45 && took_ms < 250);

	/* The grace ends a waiting enter. */
	started_ms = now_ms();
	error = rf_server_enter(server, &turn, 5000, 0, 0);
	took_ms = now_ms() - started_ms;
	expect_number("grace runs out", error, ENETUNREACH);
	expect("grace ends the wait", took_ms < 600);

	/* Past the grace every call fails at once. */
	for (index = 0; index < 10; index++) {
		started_ms = now_ms();
		error = rf_server_enter(server, &turn, 5000, 0, 0);
		took_ms = now_ms() - started_ms;
		expect_number("after the grace", error, ENETUNREACH);
		expect("after the grace at once", took_ms <= 5);
	}
	error = rf_server_ready(server, &connected);
	expect_number("ready after the grace", error, ENETUNREACH);

	/* A loss that lasts is offline, though the tries go on. */
	reached = wait_phase(RF_PHASE_OFFLINE);
	expect("offline after a long loss", reached);
	tried = tries();
	sleep_ms(700);
	expect("tries go on while offline", tries() > tried);
	set_open_error(0);
	reached = wait_phase(RF_PHASE_CONNECTED);
	expect("connected from offline", reached);
	finish(server);
}

/* A call that hears nothing is a silence, until something arrives. */
static void
test_silence(
	void)
{
	struct rf_server_options options;
	struct rf_server *server;
	struct caller caller;
	int64_t started_ms;
	int64_t until_ms;
	int connected;
	int silent;
	int error;

	fresh(&options);
	server = start_connected(&options);
	silent = rf_server_silent(server, now_ms(), &until_ms);
	expect_number("no call, no silence", silent, 0);
	expect("nothing waited for", until_ms == INT64_MAX);

	rf_fake_stall(HOST, 1);
	started_ms = now_ms();
	caller_start(&caller, server, 5000, 0);
	caller_wait_entered(&caller);
	silent = rf_server_silent(server, now_ms(), &until_ms);
	expect_number("not yet silent", silent, 0);
	expect("silence comes after the time", until_ms >= started_ms + 195 && until_ms < started_ms + 500);
	error = rf_server_ready(server, &connected);
	expect_number("ready before the silence", error, 0);

	sleep_ms(300);
	error = rf_server_ready(server, &connected);
	expect_number("silent server", error, ETIMEDOUT);
	silent = rf_server_silent(server, now_ms(), &until_ms);
	expect_number("silent", silent, 1);
	error = rf_server_ready(server, &connected);
	expect_number("stays silent", error, ETIMEDOUT);

	rf_server_heard(server);
	error = rf_server_ready(server, &connected);
	expect_number("heard ends the silence", error, 0);
	sleep_ms(300);
	error = rf_server_ready(server, &connected);
	expect_number("silent again", error, ETIMEDOUT);

	rf_fake_stall(HOST, 0);
	(void)pthread_join(caller.thread, NULL);
	expect_number("the call went on", caller.call_error, 0);
	error = rf_server_ready(server, &connected);
	expect_number("an answer ends the silence", error, 0);
	expect_number("connected after it", connected, 1);
	expect_number("same connection", tries(), 1);

	/* A change that is slow is no silence. */
	rf_fake_stall(HOST, 1);
	caller_start(&caller, server, 5000, 1);
	caller_wait_entered(&caller);
	sleep_ms(300);
	error = rf_server_ready(server, &connected);
	expect_number("a patient call is no silence", error, 0);
	rf_fake_stall(HOST, 0);
	(void)pthread_join(caller.thread, NULL);
	finish(server);
}

/* A silence with no call under way is probed. */
static void
test_probe(
	void)
{
	struct rf_server_options options;
	struct rf_server *server;
	struct caller caller;
	unsigned looks;
	int connected;
	int reached;
	int error;

	/* The probe answers: the same connection goes on. */
	fresh(&options);
	server = start_connected(&options);
	rf_fake_stall(HOST, 1);
	caller_start(&caller, server, 400, 0);
	caller_wait_entered(&caller);
	looks = rf_fake_calls(HOST, "look");
	sleep_ms(300);
	error = rf_server_ready(server, &connected);
	expect_number("silent before the probe", error, ETIMEDOUT);
	(void)pthread_join(caller.thread, NULL);
	expect_number("the call ran out of time", caller.call_error, ETIMEDOUT);
	sleep_ms(80);
	rf_fake_stall(HOST, 0);
	sleep_ms(150);
	error = rf_server_ready(server, &connected);
	expect_number("probe ends the silence", error, 0);
	expect_number("connected", connected, 1);
	expect_number("one probe", rf_fake_calls(HOST, "look"), looks + 1);
	expect_number("same connection", tries(), 1);

	/* The probe does not answer: the connection is dropped. */
	rf_fake_stall(HOST, 1);
	caller_start(&caller, server, 400, 0);
	caller_wait_entered(&caller);
	sleep_ms(300);
	error = rf_server_ready(server, &connected);
	expect_number("silent again", error, ETIMEDOUT);
	(void)pthread_join(caller.thread, NULL);
	reached = wait_phase(RF_PHASE_CONNECTING);
	expect("a silent probe drops the connection", reached);
	rf_fake_stall(HOST, 0);
	reached = wait_phase(RF_PHASE_CONNECTED);
	expect("connected after the drop", reached);
	expect_number("a second connection", tries(), 2);
	finish(server);
}

/* Three calls in a row that run out of time end the connection; a success forgets them. */
static void
test_timeouts(
	void)
{
	struct rf_server_options options;
	struct rf_server *server;
	int reached;
	int error;
	int index;

	fresh(&options);
	server = start_connected(&options);
	stall_plan(150);
	for (index = 0; index < 2; index++) {
		error = look_once(server, 40);
		expect_number("timeout", error, ETIMEDOUT);
	}
	stall_plan(0);
	error = look_once(server, 1000);
	expect_number("a success in between", error, 0);
	stall_plan(150);
	for (index = 0; index < 2; index++) {
		error = look_once(server, 40);
		expect_number("timeout", error, ETIMEDOUT);
	}
	sleep_ms(100);
	expect_number("two are not enough", tries(), 1);
	error = look_once(server, 40);
	expect_number("third timeout", error, ETIMEDOUT);
	stall_plan(0);
	reached = wait_phase(RF_PHASE_CONNECTED);
	sleep_ms(50);
	expect("connected again", reached);
	expect_number("third timeout reconnects", tries(), 2);
	finish(server);
}

/* Eight threads calling while the connection is cut and the server is stopped. */
static void
test_cut_and_stop(
	void)
{
	struct rf_server_options options;
	struct rf_server *server;
	struct caller callers[8];
	int64_t started_ms;
	int round;
	int index;
	int reached;

	/*
	 * A cut: the calls end with ENOTCONN and the next ones succeed.  The
	 * calls linger after the answer, so that a close that did not wait for
	 * them would find one.
	 */
	fresh(&options);
	server = start_connected(&options);
	stall_plan(50);
	atomic_store(&wrap_linger_ms, 80);
	for (index = 0; index < 8; index++)
		caller_start(&callers[index], server, 3000, 0);
	sleep_ms(15);
	rf_fake_cut(HOST);
	started_ms = now_ms();
	for (index = 0; index < 8; index++) {
		(void)pthread_join(callers[index].thread, NULL);
		expect("a cut call ends", callers[index].call_error == ENOTCONN || callers[index].call_error == 0);
	}
	expect("cut calls return within a second", now_ms() - started_ms < 1000);
	reached = wait_phase(RF_PHASE_CONNECTED);
	expect("connected after the cut", reached);
	expect_number("one reconnection", tries(), 2);
	atomic_store(&wrap_linger_ms, 0);

	/* A stop while calls are blocked: all end within a second. */
	for (round = 0; round < 3; round++) {
		rf_fake_stall(HOST, 1);
		for (index = 0; index < 8; index++)
			caller_start(&callers[index], server, 5000, 0);
		sleep_ms(50);
		started_ms = now_ms();
		rf_server_stop(server);
		expect("stop returns within a second", now_ms() - started_ms < 1000);
		for (index = 0; index < 8; index++) {
			(void)pthread_join(callers[index].thread, NULL);
			expect("a stopped call ends", callers[index].enter_error == ECANCELED || callers[index].call_error == ECANCELED || callers[index].call_error == ENOTCONN);
		}
		rf_server_close(server);
		rf_fake_stall(HOST, 0);
		if (round < 2) {
			fresh(&options);
			server = start_connected(&options);
		}
	}
}

/* A stop during a try that does not answer. */
static void
test_stop_during_open(
	void)
{
	struct rf_server_options options;
	struct rf_server *server;
	struct rf_turn turn;
	struct caller caller;
	int64_t started_ms;
	int error;

	fresh(&options);
	options.grace_ms = 5000;
	rf_fake_stall(HOST, 1);
	server = start(&options);
	caller_start(&caller, server, 5000, 0);
	sleep_ms(80);
	started_ms = now_ms();
	rf_server_stop(server);
	expect("stop during open returns", now_ms() - started_ms < 1000);
	(void)pthread_join(caller.thread, NULL);
	expect_number("a waiting enter is cancelled", caller.enter_error, ECANCELED);
	error = rf_server_enter(server, &turn, 100, 0, 0);
	expect_number("enter after stop", error, ECANCELED);
	rf_server_close(server);
	rf_fake_stall(HOST, 0);
}

/* A refused or asking server waits for a retry. */
static void
test_retry(
	void)
{
	static const int errors[] = { EPERM, EAGAIN };
	struct rf_server_options options;
	struct rf_server *server;
	enum rf_phase phase;
	size_t index;
	int reached;

	for (index = 0; index < 2; index++) {
		fresh(&options);
		set_open_error(errors[index]);
		phase = RF_PHASE_FAILED;
		if (errors[index] == EAGAIN)
			phase = RF_PHASE_QUESTION;
		server = start(&options);
		reached = wait_phase(phase);
		expect("stopped", reached);
		rf_server_retry(server);
		sleep_ms(80);
		expect_number("a retry tries once more", tries(), 2);
		expect_number("still stopped", rf_server_phase(server), phase);
		set_open_error(0);
		rf_server_retry(server);
		reached = wait_phase(RF_PHASE_CONNECTED);
		expect("a retry connects", reached);
		finish(server);
	}
}

/* A retry on a standing connection looks at it, as after a sleep. */
static void
test_retry_connected(
	void)
{
	struct rf_server_options options;
	struct rf_server *server;
	struct rf_turn turn;
	unsigned looks;
	int64_t started_ms;
	int64_t took_ms;
	int connected;
	int reached;
	int error;

	fresh(&options);
	server = start_connected(&options);
	looks = rf_fake_calls(HOST, "look");
	rf_server_retry(server);
	sleep_ms(50);
	expect_number("a retry looks", rf_fake_calls(HOST, "look"), looks + 1);
	expect_number("same connection", tries(), 1);

	/* The look does not answer within wake_ms: the enter waits for it and then for the grace. */
	rf_fake_stall(HOST, 1);
	rf_server_retry(server);
	error = rf_server_ready(server, &connected);
	expect_number("being checked", error, 0);
	expect_number("not connected while checked", connected, 0);
	started_ms = now_ms();
	error = rf_server_enter(server, &turn, 5000, 0, 0);
	took_ms = now_ms() - started_ms;
	expect_number("enter waits out a dead look", error, ENETUNREACH);
	expect("it waited for the look", took_ms >= 190);
	rf_fake_stall(HOST, 0);
	reached = wait_phase(RF_PHASE_CONNECTED);
	expect("connected after it", reached);
	finish(server);
}

/* A call that is given up ends soon. */
static void
test_give_up(
	void)
{
	struct rf_server_options options;
	struct rf_server *server;
	struct caller caller;
	int64_t started_ms;

	fresh(&options);
	server = start_connected(&options);
	rf_fake_stall(HOST, 1);
	caller_start(&caller, server, 5000, 0);
	caller_wait_entered(&caller);
	sleep_ms(30);
	started_ms = now_ms();
	rf_server_give_up(server, &caller.turn);
	(void)pthread_join(caller.thread, NULL);
	expect_number("given up", caller.call_error, ECANCELED);
	expect("given up soon", now_ms() - started_ms < 500);
	rf_fake_stall(HOST, 0);
	finish(server);
}

/* Counts the threads of this process. */
static int
count_threads(
	void)
{
	DIR *directory;
	struct dirent *entry;
	int count;

	directory = opendir("/proc/self/task");
	if (directory == NULL)
		return 0;

	count = 0;
	for (entry = readdir(directory); entry != NULL; entry = readdir(directory)) {
		if (entry->d_name[0] != '.')
			count++;
	}
	(void)closedir(directory);

	return count;
}

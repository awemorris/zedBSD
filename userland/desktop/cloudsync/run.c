/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Puts one account together and takes it apart (run.h).
 *
 * The order of putting together is: the service's functions and the lines, the
 * id of the service's top, the account and its mount, the mount's place, the
 * mount itself, the store and what was left in it, the tree, the transfers, and
 * the threads.  The mount comes before the store: when a program still holds a
 * file an earlier daemon handed over, the mount fails and the store is not
 * touched at all.
 *
 * Threads of one account: the daemon's own thread for the account (begin, the
 * rounds, end), three that send the changes, one that takes the table's
 * commits into the tree, one that keeps the account (progress, old copies,
 * bytes not rescued yet) and four that serve the mount.
 * While the mount is refused because a program still holds an earlier one, one
 * more wakes the daemon's thread to try again.  run_lock guards the list of
 * runs and nothing else; it is innermost, and nothing is called while it is
 * held.  A run's rescue_lock is outside the account's and the store's locks.
 *
 * While an account is being taken away it stays mounted, but held: no writing
 * request is taken, the senders and the keeper do nothing, the fetches are
 * closed and no file is moved into the home on the control's behalf.  The
 * account's thread stops and resumes it; a run's gate keeps the serving
 * threads from a request while that is changed.
 */

#include "userland/desktop/cloudsync/run.h"

#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/engine.h"
#include "userland/desktop/cloudsync/fetch.h"
#include "userland/desktop/cloudsync/gdrive.h"
#include "userland/desktop/cloudsync/mount.h"
#include "userland/desktop/cloudsync/numbers.h"
#include "userland/desktop/cloudsync/onedrive.h"
#include "userland/desktop/cloudsync/remote.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/stream.h"
#include "userland/desktop/libonline/tls.h"
#include "userland/desktop/portable.h"
#include "userland/base/libuserfs/userfs.h"

#include <keiland/keiland_online_account.h>
#include <keiland/keiland_settings.h>
#include <keiland/keiland_tr.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define RUN_SERVERS		4
#define RUN_SENDERS		3		/* a large file on one does not hold up the others */
#define RUN_FETCH_LINES		3
#define RUN_PLACES		99U		/* "OneDrive" to "OneDrive 99" */
#define RUN_CLOUD_FOLDER	"Cloud"		/* the home's folder of the mounts, not translated */
#define RUN_BOOT_BYTES		32U
#define RUN_MOUNT_WAIT_SECONDS	2U
#define RUN_SEND_IDLE_MS	30000LL		/* the sender waits at most this for a change */
#define RUN_SEND_LEAST_MS	100LL
#define RUN_SEND_ERROR_MS	30000		/* after a step that failed */
#define RUN_SEND_PAUSED_MS	1000
#define RUN_WAKE_MS		5000LL		/* the daemon is woken for the counts at most this often */
#define RUN_SERVE_RETRY_MS	100
#define RUN_SPACE_MS		600000LL
#define RUN_SPACE_BLOCK		4096ULL
#define RUN_SPACE_NODES		1000000ULL
#define RUN_KEEP_MS		1000LL		/* the keeper looks this often */
#define RUN_ROOM_MS		600000LL	/* old copies go when the disk is short */
#define RUN_RESCUE_MS		300000LL	/* bytes not rescued are tried again */
#define RUN_GROWN_MS		30000LL		/* the disk's free space is looked at, for a rescue */
#define RUN_GROWN_BYTES		(16ULL * 1024ULL * 1024ULL)
#define RUN_MOUNT_RETRY_MS	2000LL		/* a busy mount is tried again */
#define RUN_MOUNT_SLOW_MS	30000LL		/* ... less often once busy this long */
#define RUN_MOUNT_SLOW_AFTER_MS	600000LL
#define RUN_LEAST_MS		100LL		/* of a time scaled for the tests */

/* The tests run the daemon's clock faster (see libonline's daemon.c). */
#ifndef OL_DAEMON_TIME_DIV
#define OL_DAEMON_TIME_DIV	1LL
#endif

/* The table's key of the folder the store's strays are copied into, once made. */
#define RUN_RESCUE_KEY		"k/rescue"
/* The table's key of the folder files not synced are moved into. */
#define RUN_MOVED_KEY		"k/moved"

/* The table's key that says it was found damaged and the store has not yet recovered. */
#define RUN_DAMAGED_KEY		"k/damaged"

/* The most accounts cl_run_each takes at once. */
#define RUN_EACH_MAX		32U

/* Work of the control's waiting for an account's sending thread. */
struct run_work {
	void (*job)(void *context, struct cl_run_view *view, struct cl_line *line);
	void *context;
};

/* One of the threads that send, with its own line. */
struct run_sender {
	struct cl_run *run;
	struct cl_line line;
	pthread_t thread;
};

/* A change of the batch under way, for the progress the daemon shows. */
struct run_upload {
	uint64_t seq;
	uint64_t size;
	int queued;				/* seen in this look at the queue */
};

/* The changes under way (in seq order), and what of the batch is done.  The keeper's own. */
struct run_batch {
	struct run_upload *uploads;
	size_t count;
	size_t room;
	uint64_t finished;			/* bytes of the changes that left the queue done */
	uint64_t files;				/* how many left the queue done */
	int percent;				/* the highest percent of the batch; -1: none yet */
	int down_percent;			/* the same of the files being fetched */
	int both_percent;			/* the same of sent and fetched together, while both run */
	int64_t done;				/* the last told */
	int64_t total;
	struct ol_work work;			/* the last told */
	int told;				/* 1 once the daemon was told */
};

/*
 * One account that has begun.  It is in the list from cl_run_begin until
 * cl_run_end; the daemon's thread of the account builds and frees it.
 */
struct cl_run {
	struct cl_run *next;			/* guarded by run_lock */
	struct ol_worker *worker;
	unsigned service;
	char id[33];
	const struct ol_service *row;
	unsigned damaged;			/* the table was damaged and the store has not yet recovered */

	/* The service. */
	struct cl_onedrive *onedrive;
	struct cl_gdrive *gdrive;
	const struct cl_remote *remote;
	void *remote_ctx;

	/* The lines: the account's thread, the fetches; each sender has its own. */
	struct cl_line round_line;
	struct cl_line fetch_lines[RUN_FETCH_LINES];
	struct run_sender senders[RUN_SENDERS];

	/* The account, as far as it is put together. */
	int assembled;				/* 1: the account is mounted */
	struct cl_account *account;
	struct cl_account *published;		/* guarded by run_lock: what the queue's functions get */
	struct cl_mount *mount;
	struct userfs_session *session;
	struct cl_store *store;
	struct cl_numbers *numbers;		/* the folders' numbers kept for a daemon after; NULL: not kept */
	struct cl_fetch *fetch;
	char mount_path[PATH_MAX];		/* guarded by run_lock; "" until chosen */
	char rescue[PATH_MAX];			/* where the store's strays go; fixed once the store is open */
	char boot[RUN_BOOT_BYTES + 1U];		/* the store keeps this pointer while it is open */
	int ready;				/* guarded by run_lock: MOUNTS tells of it */

	/* The threads. */
	int stop_pipe[2];
	int stopping;				/* atomic */
	int gone;				/* atomic: the mount is gone */
	pthread_t watcher;
	pthread_t keeper;
	pthread_t servers[RUN_SERVERS];
	int watching;
	int keeping;
	int sending;				/* how many senders run */
	int serving;

	/* The mount while it is refused as busy: the thread that wakes the daemon's to try again. */
	int busy;				/* the last assembly found the mount busy */
	int retry_pipe[2];
	pthread_t retrier;
	int retrying;
	int64_t busy_since;

	/* One copy into the rescue folder at a time: the keeper's and the control's. */
	pthread_mutex_t rescue_lock;

	/* The daemon's wakes for the queue's counts, the senders'; guarded by wake_lock. */
	pthread_mutex_t wake_lock;
	size_t wake_waiting;
	size_t wake_blocked;
	int64_t woke;
	int wake_pending;

	/* A request is answered, or a sender works, only while nothing is being stopped. */
	pthread_mutex_t gate_lock;
	pthread_cond_t gate_idle;		/* a request or a sender's work ended, or the gate opened */
	unsigned serving_now;			/* requests being answered; guarded by gate_lock */
	unsigned sending_now;			/* senders in a job or a step; guarded by gate_lock */
	int gate_closed;			/* guarded by gate_lock: no request is taken */
	int quiet;				/* guarded by gate_lock: the senders and the keeper do nothing */

	/* The account being taken away. */
	int leaving;				/* guarded by run_lock: the writing is stopped */
	int unfetched;				/* guarded by run_lock: the fetches are closed */
	unsigned moving;			/* guarded by run_lock: files being moved into the home */
	int no_room;				/* guarded by run_lock: a fetch stopped for want of room */

	/* The control's: calls of cl_run_each under way, and work for the sender. */
	unsigned users;				/* guarded by run_lock */
	struct run_work jobs[CL_RUN_JOBS];	/* guarded by run_lock */
	unsigned job_count;			/* guarded by run_lock */

	/* The service's space. */
	int space_told;
	int64_t space_due;
};

static pthread_mutex_t run_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t run_idle = PTHREAD_COND_INITIALIZER;	/* a run's users went to none; with run_lock */
static struct cl_run *runs;			/* guarded by run_lock */
static struct cl_run_stream *run_streams;	/* the stream's calls under way; guarded by run_lock */
static pthread_mutex_t place_lock = PTHREAD_MUTEX_INITIALIZER;	/* one place chosen at a time; before run_lock */
static pthread_mutex_t words_lock = PTHREAD_MUTEX_INITIALIZER;	/* the catalogs are the process's: one thread at a time; taken last */
static char boot_value[RUN_BOOT_BYTES + 1U];	/* guarded by place_lock; "" until read */

static struct cl_run *run_find(struct ol_worker *worker);
static int run_new(struct ol_worker *worker, struct cl_run **run);
static void run_free(struct cl_run *run);
static int run_open_account(struct cl_run *run);
static int run_open_store(struct cl_run *run);
static int run_open_numbers(struct cl_run *run);
static int run_numbers_path(const char *id, char *path, size_t room);
static int run_open_unmounted(struct ol_worker *worker, struct cl_run **run);
static void run_close_unmounted(struct cl_run *run);
static const char *run_service_name(const struct cl_run *run);
static void run_gate_close(struct cl_run *run);
static void run_gate_open(struct cl_run *run);
static void run_gate_enter(struct cl_run *run);
static void run_gate_leave(struct cl_run *run);
static int run_quiet(struct cl_run *run);
static int run_send_enter(struct cl_run *run);
static int run_send_leave(struct cl_run *run);
static void run_view(struct cl_run *run, struct cl_run_view *view);
static int run_stream_usable(const struct cl_run *run);
static void run_users_done_locked(struct cl_run *run);
static void run_streams_stop_locked(const struct cl_run *run);
static void run_jobs(struct cl_run *run, struct cl_line *line);
static void run_drop_jobs(struct cl_run *run);
static struct cl_account *run_published(void *context);
static int run_open(struct ol_worker *worker, struct cl_run **run);
static int run_open_service(struct cl_run *run);
static int run_open_line(const struct cl_run *run, struct cl_line *line);
static void run_close_line(struct cl_line *line);
static void run_close(struct cl_run *run);
static int run_assemble(struct cl_run *run);
static int run_assemble_parts(struct cl_run *run);
static int run_start_threads(struct cl_run *run);
static void run_disassemble(struct cl_run *run);
static int run_root_known(struct ol_db *db, int *known);
static int run_root_ask(struct cl_run *run, struct ol_outcome *outcome);
static int run_place(struct cl_run *run);
static int run_place_locked(struct cl_run *run);
static void run_place_reason(struct cl_run *run, int error);
static int run_place_folder(char folder[PATH_MAX]);
static int run_place_kept(struct cl_run *run, const char *folder, char path[PATH_MAX], int *usable);
static int run_place_fresh(struct cl_run *run, const char *folder, char path[PATH_MAX]);
static int run_place_try(struct cl_run *run, const char *path, int kept);
static int run_place_held(const struct cl_run *run, const char *path);
static int run_directory_empty(const char *path, int *empty);
static const char *run_boot_locked(void);
static int run_boot_read(const char *path, char value[RUN_BOOT_BYTES + 1U]);
static void run_boot_random(char value[RUN_BOOT_BYTES + 1U]);
static int run_rescue_folder(const struct cl_run *run, char *path, size_t room);
static void run_rescue_name(const struct cl_run *run, char *name, size_t room);
static const char *run_language_locked(void);
static void run_word(void *context, enum cl_word which, char *out, size_t room);
static int run_is_conflict_word(void *context, const char *word, size_t length);
static void run_rescue_strays(struct cl_run *run);
static void run_rescue_locked(struct cl_run *run);
static int run_strays(struct cl_store *store, uint64_t **files, size_t *count);
static int run_stray_left(struct cl_store *store, uint64_t file);
static int run_damaged(struct cl_run *run);
static void run_damage_done(struct cl_run *run);
static int run_mount_later(struct cl_run *run);
static void run_retry_stop(struct cl_run *run);
static void *run_retry(void *argument);
static void *run_keep(void *argument);
static void run_progress(struct cl_run *run, struct run_batch *batch);
static int run_batch_look(struct cl_run *run, struct run_batch *batch);
static void run_percent(uint64_t done, uint64_t total, int *highest);
static int run_batch_put(struct run_batch *batch, uint64_t seq, uint64_t size);
static size_t run_batch_find(const struct run_batch *batch, uint64_t seq);
static void run_batch_drop(struct run_batch *batch, uint64_t seq);
static uint64_t run_disk_free(const char *path);
static int64_t run_scaled(int64_t ms);
static void *run_watch(void *argument);
static void *run_send(void *argument);
static int run_send_wake(struct cl_run *run);
static void *run_serve(void *argument);
static void run_pause(const struct cl_run *run, int milliseconds);
static void run_space(struct cl_run *run);
static int run_forget_mount(struct ol_db *db, char path[PATH_MAX]);
static unsigned run_ops_how(void *context, const struct ol_change *change);
static void run_ops_send(void *context, struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned run_ops_probe(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static void run_ops_now(void *context, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int run_ops_same(void *context, const struct ol_change *change, const struct ol_settle *settle);
static unsigned run_ops_conflict(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int run_ops_join(void *context, struct ol_change *earlier, const struct ol_change *later);
static uint64_t run_ops_waits(void *context, const struct ol_change *change);

/* The queue's functions of this daemon: their context is the account's worker. */
static const struct ol_queue_ops run_queue_ops = {
	run_ops_how,
	run_ops_send,
	run_ops_probe,
	run_ops_now,
	run_ops_same,
	run_ops_conflict,
	run_ops_join,
	run_ops_waits
};

/*
 * Puts one account together when the daemon's thread of it starts.  Returns 0,
 * or an errno after which the daemon tries again later; nothing is left then.
 * An account whose service's top is not known yet is begun as it is: the first
 * round that learns the top mounts it.
 */
int
cl_run_begin(
	struct ol_worker *worker)
{
	struct cl_run *run;
	int known;
	int error;

	/* The service and the lines. */
	run = NULL;
	error = run_open(worker, &run);
	if (error != 0)
		return error;

	/* Without the top's id there is nothing to show yet. */
	error = run_root_known(ol_worker_db(worker), &known);
	if (error != 0) {
		run_close(run);
		return error;
	}
	if (known == 0) {
		(void)cl_stream_begin();
		return 0;
	}

	/* The rest of the account; a busy mount is tried again from the rounds. */
	error = run_assemble(run);
	if (error != 0 && run->busy != 0)
		error = run_mount_later(run);
	if (error != 0) {
		run_close(run);
		return error;
	}

	/* The port that reads without a copy, for all accounts; the account goes on without it. */
	(void)cl_stream_begin();

	/* Succeeded: the account is mounted, or waits for its mount. */
	return 0;
}

/*
 * One round: what the service changed is taken into the table.
 */
void
cl_run_round(
	struct ol_worker *worker,
	unsigned why,
	struct ol_outcome *outcome)
{
	struct cl_run *run;
	int known;
	int again;
	int gone;
	int cancelled;
	int error;

	(void)why;
	ol_outcome_clear(outcome);

	/* A run that is not there, or whose mount is gone, is put together again. */
	run = run_find(worker);
	if (run == NULL) {
		outcome->kind = OL_FAILED;
		errno = EIO;
		return;
	}
	gone = portable_atomic_load(&run->gone, PORTABLE_ACQUIRE);
	if (gone != 0) {
		outcome->kind = OL_FAILED;
		errno = EIO;
		return;
	}

	/* The first round that learns the top's id mounts the account; so does the one after a busy mount. */
	if (run->assembled == 0) {
		error = run_root_known(ol_worker_db(worker), &known);
		if (error != 0) {
			outcome->kind = OL_FAILED;
			errno = error;
			return;
		}
		if (known == 0) {
			error = run_root_ask(run, outcome);
			if (error != 0 || outcome->kind != OL_DONE) {
				errno = error;
				return;
			}
		}
		error = run_assemble(run);
		if (error != 0 && run->busy != 0) {
			/* Shown as waiting; nothing is read while the mount is busy. */
			error = run_mount_later(run);
			if (error == 0) {
				outcome->kind = OL_SERVER;
				errno = 0;
				return;
			}
		}
		if (error != 0) {
			/* EIO has the daemon begin the account again; the reason is told already. */
			outcome->kind = OL_FAILED;
			errno = EIO;
			return;
		}
		run_retry_stop(run);
	}

	/* The changes, a page at a time while there are more. */
	do {
		again = 0;
		error = cl_engine_round(run->account, &run->round_line, &again, outcome);
		cancelled = ol_cancel_is_set(run->round_line.cancel);
	} while (error == 0 && outcome->kind == OL_DONE && again != 0 && cancelled == 0);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		errno = error;
		return;
	}

	/* The space that df shows; a failure here is not the round's. */
	if (outcome->kind == OL_DONE && cancelled == 0)
		run_space(run);
	errno = 0;
}

/*
 * Takes one account apart when the daemon's thread of it ends.  Whatever is on
 * the way stops where it is; the table and the files keep all of it.
 */
void
cl_run_end(
	struct ol_worker *worker)
{
	struct cl_run *run;

	/* A begin that failed left nothing. */
	run = run_find(worker);
	if (run == NULL)
		return;
	run_close(run);
}

/*
 * Calls each for every mounted account, holding each one against its end.
 */
int
cl_run_each(
	int (*each)(void *context, struct cl_run_view *view),
	void *context)
{
	struct cl_run *held[RUN_EACH_MAX];
	struct cl_run_view view;
	struct cl_run *run;
	size_t count;
	size_t at;
	int result;

	/* The mounted accounts, each with one more user. */
	count = 0U;
	(void)pthread_mutex_lock(&run_lock);
	for (run = runs; run != NULL && count < RUN_EACH_MAX; run = run->next) {
		if (run->ready == 0)
			continue;
		run->users++;
		held[count] = run;
		count++;
	}
	(void)pthread_mutex_unlock(&run_lock);

	/* Each in turn, without the list's lock. */
	result = 0;
	for (at = 0; at < count; at++) {
		if (result == 0) {
			run_view(held[at], &view);
			result = each(context, &view);
		}
		(void)pthread_mutex_lock(&run_lock);
		held[at]->users--;
		if (held[at]->users == 0U)
			(void)pthread_cond_broadcast(&run_idle);
		(void)pthread_mutex_unlock(&run_lock);
	}

	return result;
}

/*
 * Reports 1 once the account is being taken away or ends, so that a long look
 * of the control's stops.
 */
int
cl_run_leaving(
	const struct cl_run_view *view)
{
	int leaving;
	int stopping;

	(void)pthread_mutex_lock(&run_lock);
	leaving = view->run->leaving != 0 || view->run->unfetched != 0;
	(void)pthread_mutex_unlock(&run_lock);
	stopping = portable_atomic_load(&view->run->stopping, PORTABLE_ACQUIRE);

	/* Either ends the look. */
	return leaving != 0 || stopping != 0;
}

/*
 * Notes that a fetch asked for stopped for want of room, or that the word is
 * over; the keeper tells it.
 */
void
cl_run_no_room(
	const struct cl_run_view *view,
	int no_room)
{
	(void)pthread_mutex_lock(&run_lock);
	view->run->no_room = no_room;
	(void)pthread_mutex_unlock(&run_lock);
}

/*
 * Hands a job to the account's sending thread and wakes it.
 */
int
cl_run_job(
	struct cl_run_view *view,
	void (*job)(void *context, struct cl_run_view *view, struct cl_line *line),
	void *context)
{
	struct cl_run *run;
	int full;

	if (view == NULL || view->run == NULL || job == NULL)
		return EINVAL;
	run = view->run;

	/* A place in the account's list. */
	full = 0;
	(void)pthread_mutex_lock(&run_lock);
	if (run->job_count == CL_RUN_JOBS) {
		full = 1;
	} else {
		run->jobs[run->job_count].job = job;
		run->jobs[run->job_count].context = context;
		run->job_count++;
	}
	(void)pthread_mutex_unlock(&run_lock);
	if (full != 0)
		return EAGAIN;

	/* The sender looks. */
	cl_account_wake_senders(view->account);

	/* Succeeded: the job waits its turn. */
	return 0;
}

/*
 * Copies the files left without a record into the rescue folder, asked for
 * again.
 */
void
cl_run_rescue(
	struct cl_run_view *view)
{
	if (view != NULL && view->run != NULL)
		run_rescue_strays(view->run);
}

/*
 * The folder files not synced are moved into, made as needed by the move: the
 * one named before, kept in the table, else
 * ~/Documents/<"Files Moved from <service>" in the screen's language>.
 * unnamed gets the name of a file whose own name was lost.
 */
int
cl_run_local_names(
	struct cl_run_view *view,
	uint64_t number,
	char *folder,
	size_t folder_room,
	char *unnamed,
	size_t unnamed_room)
{
	struct cl_run *run;
	const char *service;
	const char *home;
	char name[NAME_MAX + 1U];
	char digits[24];
	void *value;
	size_t length;
	int kept;
	int written;
	int error;

	if (view == NULL || view->run == NULL || folder == NULL || unnamed == NULL)
		return EINVAL;
	run = view->run;

	/* The folder named before. */
	value = NULL;
	length = 0U;
	error = ol_db_get(ol_worker_db(run->worker), RUN_MOVED_KEY, &value, &length);
	if (error != 0 && error != ENOENT)
		return error;
	kept = error == 0 && length > 1U && length < folder_room && ((const char *)value)[0] == '/';
	if (kept != 0) {
		memcpy(folder, value, length);
		folder[length] = '\0';
	}
	free(value);

	/* The words, in the screen's language. */
	service = "OneDrive";
	if (run->service == KL_ONLINE_SERVICE_GOOGLE)
		service = "Google Drive";
	(void)snprintf(digits, sizeof(digits), "%llu", (unsigned long long)number);
	(void)pthread_mutex_lock(&words_lock);
	(void)kl_tr_open("cloudsync", run_language_locked());
	(void)kl_tr_format(name, sizeof(name), kl_tr("Files Moved from {1}"), service, (const char *)NULL);
	(void)kl_tr_format(unnamed, unnamed_room, kl_tr("Unnamed File {1}"), digits, (const char *)NULL);
	kl_tr_close();
	(void)pthread_mutex_unlock(&words_lock);
	if (kept != 0)
		return 0;

	/* A new name, kept before anything goes there. */
	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return EINVAL;
	written = snprintf(folder, folder_room, "%s/Documents/%s", home, name);
	if (written < 0 || (size_t)written >= folder_room)
		return ENAMETOOLONG;
	error = cl_run_commit_text(ol_worker_db(run->worker), RUN_MOVED_KEY, folder);
	if (error != 0)
		return error;

	/* Succeeded: named. */
	return 0;
}

/*
 * Holds the account of an id for one call of the stream's, against its end,
 * and fills the view and the line's session.  The caller made line.cancel and
 * gives it again at each call; the line's connection is opened the first time.
 * ENETDOWN when there is no such account now or its fetches are closed.
 */
int
cl_run_stream_begin(
	struct cl_run_stream *use,
	const char *id)
{
	struct cl_run *run;
	int differs;
	int usable;
	int error;

	/* The account by its id, with one more user. */
	(void)pthread_mutex_lock(&run_lock);

	for (run = runs; run != NULL; run = run->next) {
		differs = strcmp(run->id, id);
		if (differs != 0)
			continue;
		usable = run_stream_usable(run);
		if (usable != 0)
			break;
	}
	if (run != NULL)
		run->users++;

	(void)pthread_mutex_unlock(&run_lock);
	if (run == NULL)
		return ENETDOWN;

	/* The view, the account's session and a connection of the call's own, without the list's lock. */
	run_view(run, &use->view);
	use->line.session = ol_worker_session(run->worker);
	error = 0;
	if (use->line.session == NULL)
		error = ENETDOWN;
	else if (use->line.http == NULL)
		error = ol_http_open(run->row->ca_file, &use->line.http);

	/* Listed only while the account is still usable, so that its end finds the call. */
	(void)pthread_mutex_lock(&run_lock);

	if (error == 0) {
		usable = run_stream_usable(run);
		if (usable == 0)
			error = ENETDOWN;
	}
	if (error == 0) {
		use->ended = 0;
		use->next = run_streams;
		run_streams = use;
	} else {
		run_users_done_locked(run);
	}

	(void)pthread_mutex_unlock(&run_lock);
	if (error != 0)
		return error;

	/* Succeeded: the account stays until the call ends. */
	return 0;
}

/*
 * Ends a call cl_run_stream_begin allowed; ended says after it whether the
 * account's end cancelled the call.
 */
void
cl_run_stream_end(
	struct cl_run_stream *use)
{
	struct cl_run_stream **link;

	(void)pthread_mutex_lock(&run_lock);

	for (link = &run_streams; *link != NULL; link = &(*link)->next) {
		if (*link == use) {
			*link = use->next;
			break;
		}
	}
	run_users_done_locked(use->view.run);

	(void)pthread_mutex_unlock(&run_lock);
}

/* Closes the connection of a stream's line; not between begin and end. */
void
cl_run_stream_close(
	struct cl_run_stream *use)
{
	if (use->line.http != NULL)
		ol_http_close(use->line.http);
	use->line.http = NULL;
}

/*
 * Wakes the account's round, because the service has another version of a file
 * than the tree; between begin and end.
 */
void
cl_run_stream_changed(
	struct cl_run_stream *use)
{
	ol_worker_wake(use->view.run->worker, NULL);
}

/*
 * Ends the wait the account's session keeps after the network failed, so that
 * the next call is tried at once; a wait the service asked for stays.  Between
 * begin and end.
 */
void
cl_run_stream_again(
	struct cl_run_stream *use)
{
	ol_session_network_changed(use->line.session);
}

/*
 * The queue's functions of the daemon's kind.
 */
const struct ol_queue_ops *
cl_run_queue_ops(void)
{
	return &run_queue_ops;
}

/*
 * Adds {"error":0,"mounts":[{"account","service","path"}]} to answer, from the
 * runs that are mounted.  Any thread; the disk is not read.
 */
int
cl_run_mounts(
	struct mj_value *answer)
{
	struct cl_run *run;
	struct mj_value *array;
	struct mj_value *entry;
	struct run_listed {
		char id[33];
		unsigned service;
		char path[PATH_MAX];
	} *listed;
	const char *service;
	size_t count;
	size_t room;
	size_t at;
	int error;

	/* Counts first, so that nothing is allocated with the lock held. */
	(void)pthread_mutex_lock(&run_lock);
	room = 0U;
	for (run = runs; run != NULL; run = run->next)
		room++;
	(void)pthread_mutex_unlock(&run_lock);

	listed = calloc(room + 1U, sizeof(*listed));
	if (listed == NULL)
		return ENOMEM;

	/* Copies the mounted ones. */
	(void)pthread_mutex_lock(&run_lock);
	count = 0U;
	for (run = runs; run != NULL && count < room; run = run->next) {
		if (run->ready == 0)
			continue;
		memcpy(listed[count].id, run->id, sizeof(listed[count].id));
		listed[count].service = run->service;
		memcpy(listed[count].path, run->mount_path, sizeof(listed[count].path));
		count++;
	}
	(void)pthread_mutex_unlock(&run_lock);

	/* The answer. */
	array = mj_new(MJ_ARRAY);
	if (array == NULL) {
		free(listed);
		return ENOMEM;
	}
	error = ol_json_set_integer(answer, "error", 0);
	if (error == 0)
		error = mj_attach(answer, "mounts", array);
	if (error != 0) {
		mj_free(array);
		free(listed);
		return error;
	}
	for (at = 0U; at < count && error == 0; at++) {
		entry = mj_new(MJ_OBJECT);
		if (entry == NULL) {
			error = ENOMEM;
			break;
		}
		mj_append(array, entry);
		service = "OneDrive";
		if (listed[at].service == KL_ONLINE_SERVICE_GOOGLE)
			service = "Google Drive";
		error = ol_json_set_text(entry, "account", listed[at].id);
		if (error == 0)
			error = ol_json_set_text(entry, "service", service);
		if (error == 0)
			error = ol_json_set_text(entry, "path", listed[at].path);
	}
	free(listed);
	if (error != 0)
		return error;

	/* Succeeded: the answer holds every mount. */
	return 0;
}

/*
 * Stops the account's writing before it is taken away: no new write starts,
 * no request is half done, and no file is being moved into the home.  view
 * gets the mounted account, or is left zeroed when the account is not mounted
 * (there is nothing to stop then).  EBUSY while files are being moved.
 */
int
cl_run_hold_begin(
	struct ol_worker *worker,
	struct cl_run_view *view)
{
	struct cl_run *run;
	int moving;

	memset(view, 0, sizeof(*view));
	run = run_find(worker);
	if (run == NULL || run->assembled == 0)
		return 0;

	/* A move under way ends first; none starts after this. */
	moving = 0;
	(void)pthread_mutex_lock(&run_lock);
	if (run->moving > 0U)
		moving = 1;
	else
		run->leaving = 1;
	(void)pthread_mutex_unlock(&run_lock);
	if (moving != 0)
		return EBUSY;

	/* No request is under way when the writing stops. */
	run_gate_close(run);
	cl_mount_hold(run->mount, 1);

	/* A command of the control's that looked before the stop ends first. */
	cl_account_lock(run->account);
	cl_account_unlock(run->account);
	run_gate_open(run);
	run_view(run, view);

	/* Succeeded: nothing writes any more. */
	return 0;
}

/*
 * After cl_run_hold_begin: stops the senders, the keeper and the fetches, so
 * that nothing reaches the service or the mount's files any more.  What is on
 * this computer is still read.
 */
void
cl_run_hold_quiet(
	struct ol_worker *worker)
{
	struct cl_run *run;
	int at;

	run = run_find(worker);
	if (run == NULL || run->assembled == 0)
		return;

	/* The senders end what they do and take nothing more. */
	(void)pthread_mutex_lock(&run->gate_lock);
	run->quiet = 1;
	(void)pthread_mutex_unlock(&run->gate_lock);
	for (at = 0; at < RUN_SENDERS; at++)
		ol_cancel_set(run->senders[at].line.cancel);
	cl_account_wake_senders(run->account);
	(void)pthread_mutex_lock(&run->gate_lock);
	while (run->sending_now > 0U)
		(void)pthread_cond_wait(&run->gate_idle, &run->gate_lock);
	(void)pthread_mutex_unlock(&run->gate_lock);

	/* A rescue of the keeper's under way ends; none starts while quiet. */
	(void)pthread_mutex_lock(&run->rescue_lock);
	(void)pthread_mutex_unlock(&run->rescue_lock);
	if (run->unfetched != 0)
		return;

	/* The control's calls end, and later ones get no fetches; the stream's are cancelled first. */
	(void)pthread_mutex_lock(&run_lock);
	run->unfetched = 1;
	run_streams_stop_locked(run);
	while (run->users > 0U)
		(void)pthread_cond_wait(&run_idle, &run_lock);
	(void)pthread_mutex_unlock(&run_lock);

	/* The fetches close while no request is answered. */
	run_gate_close(run);
	cl_fetch_close(run->fetch);
	run->fetch = NULL;
	run_gate_open(run);
}

/*
 * Lets a held account go on as before.  Nothing happens to one that is not
 * held.
 */
void
cl_run_hold_end(
	struct ol_worker *worker)
{
	struct cl_fetch_options options;
	struct cl_run *run;
	int at;
	int error;

	run = run_find(worker);
	if (run == NULL || run->assembled == 0 || run->leaving == 0)
		return;

	/* The fetches and the writing come back while no request is answered. */
	error = 0;
	run_gate_close(run);
	if (run->unfetched != 0) {
		for (at = 0; at < RUN_FETCH_LINES; at++)
			ol_cancel_reset(run->fetch_lines[at].cancel);
		memset(&options, 0, sizeof(options));
		options.mount = run->mount;
		memcpy(options.lines, run->fetch_lines, sizeof(options.lines));
		error = cl_fetch_open(&options, &run->fetch);
		if (error == 0)
			cl_mount_serving(run->mount, run->session, run->fetch);
	}
	cl_mount_hold(run->mount, 0);
	(void)pthread_mutex_lock(&run_lock);
	run->unfetched = 0;
	run->leaving = 0;
	(void)pthread_mutex_unlock(&run_lock);
	run_gate_open(run);

	/* The senders go on. */
	for (at = 0; at < RUN_SENDERS; at++)
		ol_cancel_reset(run->senders[at].line.cancel);
	(void)pthread_mutex_lock(&run->gate_lock);
	run->quiet = 0;
	(void)pthread_mutex_unlock(&run->gate_lock);
	cl_account_wake_senders(run->account);
	if (error == 0)
		return;

	/* Without the fetches the account is put together again. */
	portable_atomic_store(&run->gone, 1, PORTABLE_RELEASE);
	(void)pthread_mutex_lock(&run_lock);
	run->ready = 0;
	(void)pthread_mutex_unlock(&run_lock);
	ol_worker_wake(run->worker, NULL);
}

/*
 * Before files are moved into the home for the control: EBUSY while the
 * account is being taken away.  Each success is ended by cl_run_move_end.
 */
int
cl_run_move_begin(
	struct cl_run_view *view)
{
	struct cl_run *run;
	int leaving;

	run = view->run;
	(void)pthread_mutex_lock(&run_lock);
	leaving = run->leaving;
	if (leaving == 0)
		run->moving++;
	(void)pthread_mutex_unlock(&run_lock);
	if (leaving != 0)
		return EBUSY;

	/* Succeeded: the account stays until the move ends. */
	return 0;
}

/* Ends a move cl_run_move_begin allowed. */
void
cl_run_move_end(
	struct cl_run_view *view)
{
	struct cl_run *run;

	run = view->run;
	(void)pthread_mutex_lock(&run_lock);
	run->moving--;
	(void)pthread_mutex_unlock(&run_lock);
}

/*
 * The account for counting, keeping and forgetting what is only on this
 * computer: the mounted one, else its table and store opened for this call
 * alone, with no network and no mount (EBUSY while a program still uses a
 * mount left behind).  Ended by cl_run_leave_close.  On the account's thread.
 */
int
cl_run_leave_open(
	struct ol_worker *worker,
	struct cl_run_view *view,
	int *mounted)
{
	struct cl_run *run;
	int error;

	memset(view, 0, sizeof(*view));
	*mounted = 0;
	run = run_find(worker);
	if (run != NULL && run->assembled != 0) {
		run_view(run, view);
		*mounted = 1;
		return 0;
	}
	error = run_open_unmounted(worker, &run);
	if (error != 0)
		return error;
	run_view(run, view);

	/* Succeeded: opened for this call. */
	return 0;
}

/* Closes what cl_run_leave_open opened. */
void
cl_run_leave_close(
	struct cl_run_view *view,
	int mounted)
{
	if (mounted == 0 && view->run != NULL)
		run_close_unmounted(view->run);
}

/* Removes the table of folder numbers of an account taken away. */
void
cl_run_leave_remove_numbers(
	struct ol_worker *worker)
{
	const struct ol_account *account;
	char path[PATH_MAX];
	int error;

	account = ol_worker_account(worker);
	if (account == NULL)
		return;
	error = run_numbers_path(account->id, path, sizeof(path));
	if (error == 0)
		(void)unlink(path);
}

/* Removes the empty directory a mount was at, once no program uses it. */
void
cl_run_leave_remove_place(
	struct ol_worker *worker)
{
	char path[PATH_MAX];
	int error;

	error = run_forget_mount(ol_worker_db(worker), path);
	if (error == 0 && path[0] != '\0')
		(void)rmdir(path);
}

/* "<service> Not Synced <date>", the folder kept files go into, in the screen's language. */
void
cl_run_kept_name(
	struct cl_run_view *view,
	const char *date,
	char *name,
	size_t room)
{
	const char *service;

	service = run_service_name(view->run);
	(void)pthread_mutex_lock(&words_lock);
	(void)kl_tr_open("cloudsync", run_language_locked());
	(void)kl_tr_format(name, room, kl_tr("{1} Not Synced {2}"), service, date, (const char *)NULL);
	kl_tr_close();
	(void)pthread_mutex_unlock(&words_lock);
}

/* The name of a file whose own name was lost, in the screen's language. */
void
cl_run_unnamed_name(
	uint64_t number,
	char *name,
	size_t room)
{
	char digits[24];

	(void)snprintf(digits, sizeof(digits), "%llu", (unsigned long long)number);
	(void)pthread_mutex_lock(&words_lock);
	(void)kl_tr_open("cloudsync", run_language_locked());
	(void)kl_tr_format(name, room, kl_tr("Unnamed File {1}"), digits, (const char *)NULL);
	kl_tr_close();
	(void)pthread_mutex_unlock(&words_lock);
}

/* Commits one text value into a table. */
int
cl_run_commit_text(
	struct ol_db *db,
	const char *key,
	const char *text)
{
	struct ol_batch *batch;
	int error;

	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		return error;
	error = ol_batch_put(batch, key, text, strlen(text));
	if (error == 0)
		error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0)
		return error;

	/* Succeeded: the value is on the disk. */
	return 0;
}

/* Returns the run of a worker, or NULL; only its own thread uses it for long. */
static struct cl_run *
run_find(
	struct ol_worker *worker)
{
	struct cl_run *run;

	(void)pthread_mutex_lock(&run_lock);
	for (run = runs; run != NULL; run = run->next) {
		if (run->worker == worker)
			break;
	}
	(void)pthread_mutex_unlock(&run_lock);

	return run;
}

/*
 * Returns the account the queue's functions work on, or NULL.  The account is
 * closed only after every thread that runs the queue has ended.
 */
static struct cl_account *
run_published(
	void *context)
{
	struct cl_run *run;
	struct cl_account *account;

	account = NULL;
	(void)pthread_mutex_lock(&run_lock);
	for (run = runs; run != NULL; run = run->next) {
		if (run->worker == context) {
			account = run->published;
			break;
		}
	}
	(void)pthread_mutex_unlock(&run_lock);

	return account;
}

/* A run of the worker's account with its locks, not in the list. */
static int
run_new(
	struct ol_worker *worker,
	struct cl_run **run)
{
	const struct ol_account *account;
	struct cl_run *made;
	int error;

	account = ol_worker_account(worker);
	if (account == NULL)
		return EPROTONOSUPPORT;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->worker = worker;
	made->service = account->service;
	(void)snprintf(made->id, sizeof(made->id), "%s", account->id);
	made->damaged = (unsigned)ol_worker_damaged(worker);
	made->stop_pipe[0] = -1;
	made->stop_pipe[1] = -1;
	made->retry_pipe[0] = -1;
	made->retry_pipe[1] = -1;

	/* The locks, each undone when a later one fails. */
	error = pthread_mutex_init(&made->rescue_lock, NULL);
	if (error != 0) {
		free(made);
		return error;
	}
	error = pthread_mutex_init(&made->wake_lock, NULL);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->rescue_lock);
		free(made);
		return error;
	}
	error = pthread_mutex_init(&made->gate_lock, NULL);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->wake_lock);
		(void)pthread_mutex_destroy(&made->rescue_lock);
		free(made);
		return error;
	}
	error = pthread_cond_init(&made->gate_idle, NULL);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->gate_lock);
		(void)pthread_mutex_destroy(&made->wake_lock);
		(void)pthread_mutex_destroy(&made->rescue_lock);
		free(made);
		return error;
	}
	*run = made;

	/* Succeeded: empty. */
	return 0;
}

/* Frees a run whose account is closed: its service and its locks. */
static void
run_free(
	struct cl_run *run)
{
	if (run->onedrive != NULL)
		cl_onedrive_close(run->onedrive);
	if (run->gdrive != NULL)
		cl_gdrive_close(run->gdrive);
	(void)pthread_cond_destroy(&run->gate_idle);
	(void)pthread_mutex_destroy(&run->gate_lock);
	(void)pthread_mutex_destroy(&run->wake_lock);
	(void)pthread_mutex_destroy(&run->rescue_lock);
	free(run);
}

/* Makes a run with its service and lines, and puts it into the list. */
static int
run_open(
	struct ol_worker *worker,
	struct cl_run **run)
{
	struct cl_run *made;
	int at;
	int error;

	/* A session is what every call of the service goes through. */
	if (ol_worker_session(worker) == NULL)
		return EPROTONOSUPPORT;
	error = run_new(worker, &made);
	if (error != 0)
		return error;

	/* The service and the lines; the daemon's thread keeps its own connection. */
	error = run_open_service(made);
	for (at = 0; at < RUN_FETCH_LINES && error == 0; at++)
		error = run_open_line(made, &made->fetch_lines[at]);
	for (at = 0; at < RUN_SENDERS && error == 0; at++) {
		made->senders[at].run = made;
		error = run_open_line(made, &made->senders[at].line);
	}
	if (error == 0)
		error = run_damaged(made);
	if (error != 0) {
		run_close(made);
		return error;
	}
	made->round_line.session = ol_worker_session(worker);
	made->round_line.http = ol_worker_http(worker);
	made->round_line.cancel = ol_worker_cancel(worker);
	cl_engine_set_line(&made->round_line);

	(void)pthread_mutex_lock(&run_lock);
	made->next = runs;
	runs = made;
	(void)pthread_mutex_unlock(&run_lock);
	*run = made;

	/* Succeeded: the run is in the list, not yet mounted. */
	return 0;
}

/* Opens the functions of the account's service at the address of its row. */
static int
run_open_service(
	struct cl_run *run)
{
	struct cl_onedrive_options onedrive;
	struct cl_gdrive_options gdrive;
	const struct ol_service *rows;
	size_t count;
	size_t at;
	int error;

	/* The row of the service in this daemon's table. */
	rows = cl_services(&count);
	for (at = 0U; at < count; at++) {
		if (rows[at].service == run->service)
			break;
	}
	if (at == count)
		return EPROTONOSUPPORT;
	run->row = &rows[at];

	/* Google Drive, or OneDrive of either kind of Microsoft account. */
	if (run->service == KL_ONLINE_SERVICE_GOOGLE) {
		memset(&gdrive, 0, sizeof(gdrive));
		gdrive.base = run->row->base;
		gdrive.hosts = run->row->hosts;
		gdrive.host_count = run->row->host_count;
		error = cl_gdrive_open(&gdrive, &run->gdrive);
		if (error != 0)
			return error;
		run->remote = cl_gdrive_remote(run->gdrive);
		run->remote_ctx = run->gdrive;
		return 0;
	}
	memset(&onedrive, 0, sizeof(onedrive));
	onedrive.base = run->row->base;
	error = cl_onedrive_open(&onedrive, &run->onedrive);
	if (error != 0)
		return error;
	run->remote = cl_onedrive_remote();
	run->remote_ctx = run->onedrive;

	/* Succeeded: the service's functions are ready. */
	return 0;
}

/* Gives a line its own connection and cancel; the session is the account's. */
static int
run_open_line(
	const struct cl_run *run,
	struct cl_line *line)
{
	int error;

	line->session = ol_worker_session(run->worker);
	error = ol_http_open(run->row->ca_file, &line->http);
	if (error != 0)
		return error;
	error = ol_cancel_new(&line->cancel);
	if (error != 0)
		return error;

	/* Succeeded: a thread may call on this line. */
	return 0;
}

/* Frees a line's connection and cancel. */
static void
run_close_line(
	struct cl_line *line)
{
	if (line->http != NULL)
		ol_http_close(line->http);
	line->http = NULL;
	ol_cancel_free(line->cancel);
	line->cancel = NULL;
}

/* Takes a run out of the list and frees all of it. */
static void
run_close(
	struct cl_run *run)
{
	struct cl_run **link;
	int at;

	/* MOUNTS and the queue's functions no longer find it. */
	(void)pthread_mutex_lock(&run_lock);
	for (link = &runs; *link != NULL; link = &(*link)->next) {
		if (*link == run) {
			*link = run->next;
			break;
		}
	}
	(void)pthread_mutex_unlock(&run_lock);

	/* The account, then the lines and the service. */
	run_retry_stop(run);
	run_disassemble(run);
	cl_engine_set_line(NULL);
	for (at = 0; at < RUN_FETCH_LINES; at++)
		run_close_line(&run->fetch_lines[at]);
	for (at = 0; at < RUN_SENDERS; at++)
		run_close_line(&run->senders[at].line);
	run_free(run);
}

/* Mounts the account, or leaves nothing of it. */
static int
run_assemble(
	struct cl_run *run)
{
	int error;

	run->busy = 0;
	error = run_assemble_parts(run);
	if (error != 0)
		run_disassemble(run);

	return error;
}

/*
 * The account, its mount's place, the mount, the store and what was left in
 * it, the tree, the transfers and the threads.  On a failure the parts made so
 * far stay for run_disassemble.
 */
static int
run_assemble_parts(
	struct cl_run *run)
{
	struct userfs_options session_options;
	struct cl_fetch_options fetch_options;
	int error;

	/* The account and the mount's state. */
	error = run_open_account(run);
	if (error != 0)
		return error;

	/*
	 * The mount before the store: a file an earlier daemon handed over and
	 * a program still holds keeps the directory in use, and then nothing of
	 * the store is read or changed.
	 */
	error = run_place(run);
	if (error != 0) {
		run_place_reason(run, error);
		return error;
	}
	memset(&session_options, 0, sizeof(session_options));
	session_options.directory = run->mount_path;
	session_options.name = "onedrive";
	if (run->service == KL_ONLINE_SERVICE_GOOGLE)
		session_options.name = "google-drive";
	session_options.wait_seconds = RUN_MOUNT_WAIT_SECONDS;
	error = userfs_session_open(&session_options, cl_mount_operations(), run->mount, &run->session);
	if (error == EBUSY)
		run->busy = 1;
	if (error != 0)
		return error;

	/* The store, and what a daemon before left in it. */
	error = run_open_store(run);
	if (error != 0)
		return error;
	run_damage_done(run);
	error = cl_account_attach(run->account, ol_worker_queue(run->worker), run->store);
	if (error != 0)
		return error;

	/* The folders a daemon before told the kernel of get their numbers back before any request. */
	error = run_open_numbers(run);
	if (error != 0)
		return error;
	(void)pthread_mutex_lock(&run_lock);
	run->published = run->account;
	(void)pthread_mutex_unlock(&run_lock);

	/* The transfers and the threads. */
	memset(&fetch_options, 0, sizeof(fetch_options));
	fetch_options.mount = run->mount;
	memcpy(fetch_options.lines, run->fetch_lines, sizeof(fetch_options.lines));
	error = cl_fetch_open(&fetch_options, &run->fetch);
	if (error != 0)
		return error;
	cl_mount_serving(run->mount, run->session, run->fetch);
	error = run_start_threads(run);
	if (error != 0)
		return error;

	/* Writes a daemon before did not finish. */
	cl_mount_settle_all(run->mount);
	run->assembled = 1;
	(void)pthread_mutex_lock(&run_lock);
	run->ready = 1;
	(void)pthread_mutex_unlock(&run_lock);

	/* Succeeded: the account is mounted and served. */
	return 0;
}

/* Starts the threads that watch the table, send, and serve the mount. */
static int
run_start_threads(
	struct cl_run *run)
{
	int descriptor;
	int flags;
	int status;
	int error;

	/* A pipe whose one byte tells every thread that polls to end. */
	status = pipe(run->stop_pipe);
	if (status != 0) {
		run->stop_pipe[0] = -1;
		run->stop_pipe[1] = -1;
		return errno;
	}
	(void)fcntl(run->stop_pipe[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(run->stop_pipe[1], F_SETFD, FD_CLOEXEC);

	/* A serving thread that finds nothing goes back to poll. */
	descriptor = userfs_session_descriptor(run->session);
	flags = fcntl(descriptor, F_GETFL);
	if (flags < 0)
		return errno;
	status = fcntl(descriptor, F_SETFL, flags | O_NONBLOCK);
	if (status != 0)
		return errno;

	error = pthread_create(&run->watcher, NULL, run_watch, run);
	if (error != 0)
		return error;
	run->watching = 1;
	ol_queue_counts(ol_worker_queue(run->worker), &run->wake_waiting, &run->wake_blocked);
	run->woke = 0;
	run->wake_pending = 0;
	while (run->sending < RUN_SENDERS) {
		error = pthread_create(&run->senders[run->sending].thread, NULL, run_send, &run->senders[run->sending]);
		if (error != 0)
			return error;
		run->sending++;
	}
	error = pthread_create(&run->keeper, NULL, run_keep, run);
	if (error != 0)
		return error;
	run->keeping = 1;
	while (run->serving < RUN_SERVERS) {
		error = pthread_create(&run->servers[run->serving], NULL, run_serve, run);
		if (error != 0)
			return error;
		run->serving++;
	}

	/* Succeeded: the mount is served. */
	return 0;
}

/*
 * Stops the threads and closes what run_assemble made, in the order that lets
 * each part use the ones below it until it is closed.
 */
static void
run_disassemble(
	struct cl_run *run)
{
	ssize_t written;
	int at;

	/* Nothing new finds it, and the calls under way end; the stream's are cancelled first. */
	(void)pthread_mutex_lock(&run_lock);
	run->ready = 0;
	run->published = NULL;
	run_streams_stop_locked(run);
	while (run->users > 0U)
		(void)pthread_cond_wait(&run_idle, &run_lock);
	(void)pthread_mutex_unlock(&run_lock);

	/* Every call on the way ends, and every thread is told. */
	portable_atomic_store(&run->stopping, 1, PORTABLE_RELEASE);
	for (at = 0; at < RUN_FETCH_LINES; at++)
		ol_cancel_set(run->fetch_lines[at].cancel);
	for (at = 0; at < RUN_SENDERS; at++)
		ol_cancel_set(run->senders[at].line.cancel);
	if (run->account != NULL)
		cl_account_stop(run->account);
	if (run->stop_pipe[1] >= 0) {
		do {
			written = write(run->stop_pipe[1], "", 1U);
		} while (written < 0 && errno == EINTR);
	}

	/* The threads end before what they use is closed. */
	while (run->sending > 0) {
		run->sending--;
		(void)pthread_join(run->senders[run->sending].thread, NULL);
	}
	if (run->keeping != 0)
		(void)pthread_join(run->keeper, NULL);
	run->keeping = 0;
	run_drop_jobs(run);
	if (run->watching != 0)
		(void)pthread_join(run->watcher, NULL);
	run->watching = 0;
	while (run->serving > 0) {
		run->serving--;
		(void)pthread_join(run->servers[run->serving], NULL);
	}

	/* The transfers, the mount, the account, then the store. */
	if (run->fetch != NULL)
		cl_fetch_close(run->fetch);
	run->fetch = NULL;
	if (run->mount != NULL)
		cl_mount_free(run->mount);
	run->mount = NULL;
	cl_numbers_close(run->numbers);
	run->numbers = NULL;
	if (run->session != NULL)
		userfs_session_close(run->session);
	run->session = NULL;
	if (run->account != NULL)
		cl_account_close(run->account);
	run->account = NULL;
	if (run->store != NULL)
		cl_store_close(run->store);
	run->store = NULL;

	/* The next assembly starts clean. */
	for (at = 0; at < 2; at++) {
		if (run->stop_pipe[at] >= 0)
			(void)close(run->stop_pipe[at]);
		run->stop_pipe[at] = -1;
	}
	for (at = 0; at < RUN_FETCH_LINES; at++)
		ol_cancel_reset(run->fetch_lines[at].cancel);
	for (at = 0; at < RUN_SENDERS; at++)
		ol_cancel_reset(run->senders[at].line.cancel);
	portable_atomic_store(&run->stopping, 0, PORTABLE_RELEASE);
	run->quiet = 0;
	(void)pthread_mutex_lock(&run_lock);
	run->leaving = 0;
	run->unfetched = 0;
	run->no_room = 0;
	(void)pthread_mutex_unlock(&run_lock);
	run->assembled = 0;
}

/* The account and the mount's state; the mount sets the account's hooks. */
static int
run_open_account(
	struct cl_run *run)
{
	struct cl_account_options options;
	int error;

	memset(&options, 0, sizeof(options));
	options.db = ol_worker_db(run->worker);
	options.directory = ol_worker_directory(run->worker);
	options.remote = run->remote;
	options.remote_ctx = run->remote_ctx;
	options.words.text = run_word;
	options.words.is_conflict = run_is_conflict_word;
	error = cl_account_open(&options, &run->account);
	if (error != 0)
		return error;

	/* How far a whole list was when a daemon before stopped; only shown, so a failure stops nothing. */
	(void)cl_engine_list_load(run->account);

	error = cl_mount_new(run->account, &run->mount);
	if (error != 0)
		return error;

	/* Succeeded: opened. */
	return 0;
}

/* The store, and what a daemon before left in it. */
static int
run_open_store(
	struct cl_run *run)
{
	struct cl_store_options options;
	int error;

	error = run_rescue_folder(run, run->rescue, sizeof(run->rescue));
	if (error != 0)
		return error;
	(void)pthread_mutex_lock(&place_lock);
	(void)snprintf(run->boot, sizeof(run->boot), "%s", run_boot_locked());
	(void)pthread_mutex_unlock(&place_lock);
	memset(&options, 0, sizeof(options));
	options.db = ol_worker_db(run->worker);
	options.directory = ol_worker_directory(run->worker);
	options.rescue = run->rescue;
	options.boot = run->boot;
	options.damaged = run->damaged;
	cl_mount_store_options(run->account, &options);
	error = cl_store_open(&options, &run->store);
	if (error != 0)
		return error;
	error = cl_store_recover(run->store, cl_mount_restored, run->mount);
	if (error != 0)
		return error;

	/* Succeeded: every file of it is known. */
	return 0;
}

/* The folders' numbers kept in the runtime directory, given back and noted from now on; none without one. */
static int
run_open_numbers(
	struct cl_run *run)
{
	char path[PATH_MAX];
	int error;

	error = run_numbers_path(run->id, path, sizeof(path));
	if (error != 0)
		return 0;
	error = cl_numbers_open(path, run->boot, run->account, &run->numbers);
	if (error != 0)
		return error;
	cl_mount_numbers(run->mount, run->numbers);

	/* Succeeded: kept from here on. */
	return 0;
}

/* The table of an account's folder numbers, which goes when the machine stops; ENOENT without a runtime directory. */
static int
run_numbers_path(
	const char *id,
	char *path,
	size_t room)
{
	const char *runtime;
	int written;

	runtime = getenv("XDG_RUNTIME_DIR");
	if (runtime == NULL || runtime[0] != '/')
		return ENOENT;
	written = snprintf(path, room, "%s/cloudsync-nodes-%s", runtime, id);
	if (written < 0 || (size_t)written >= room)
		return ENOENT;

	/* Succeeded: the path. */
	return 0;
}

/*
 * The account's table and store without a mount, the writing stopped: for an
 * account that is not mounted.  EBUSY while a program still uses its mount.
 */
static int
run_open_unmounted(
	struct ol_worker *worker,
	struct cl_run **run)
{
	struct cl_run *made;
	struct ol_db *db;
	struct ol_queue *queue;
	const char *directory;
	char path[PATH_MAX];
	int error;

	db = ol_worker_db(worker);
	directory = ol_worker_directory(worker);
	queue = ol_worker_queue(worker);
	if (db == NULL || directory == NULL || queue == NULL)
		return EIO;
	error = run_forget_mount(db, path);
	if (error != 0)
		return error;
	error = run_new(worker, &made);
	if (error != 0)
		return error;

	/* The parts up to the store; nothing of them reaches the service. */
	error = run_open_service(made);
	if (error == 0)
		error = run_damaged(made);
	if (error == 0)
		error = run_open_account(made);
	if (error == 0) {
		cl_mount_hold(made->mount, 1);
		error = run_open_store(made);
	}
	if (error == 0)
		error = cl_account_attach(made->account, queue, made->store);
	if (error != 0) {
		run_close_unmounted(made);
		return error;
	}
	*run = made;

	/* Succeeded: opened. */
	return 0;
}

/* Closes what run_open_unmounted opened. */
static void
run_close_unmounted(
	struct cl_run *run)
{
	if (run->mount != NULL)
		cl_mount_free(run->mount);
	if (run->account != NULL)
		cl_account_close(run->account);
	if (run->store != NULL)
		cl_store_close(run->store);
	run_free(run);
}

/* The service's name as the user knows it. */
static const char *
run_service_name(
	const struct cl_run *run)
{
	const char *service;

	service = "OneDrive";
	if (run->service == KL_ONLINE_SERVICE_GOOGLE)
		service = "Google Drive";

	return service;
}

/* Keeps the serving threads from a new request, and waits for those under way. */
static void
run_gate_close(
	struct cl_run *run)
{
	(void)pthread_mutex_lock(&run->gate_lock);
	run->gate_closed = 1;
	while (run->serving_now > 0U)
		(void)pthread_cond_wait(&run->gate_idle, &run->gate_lock);
	(void)pthread_mutex_unlock(&run->gate_lock);
}

/* Lets requests be taken again. */
static void
run_gate_open(
	struct cl_run *run)
{
	(void)pthread_mutex_lock(&run->gate_lock);
	run->gate_closed = 0;
	(void)pthread_cond_broadcast(&run->gate_idle);
	(void)pthread_mutex_unlock(&run->gate_lock);
}

/* A serving thread about to take a request. */
static void
run_gate_enter(
	struct cl_run *run)
{
	(void)pthread_mutex_lock(&run->gate_lock);
	while (run->gate_closed != 0)
		(void)pthread_cond_wait(&run->gate_idle, &run->gate_lock);
	run->serving_now++;
	(void)pthread_mutex_unlock(&run->gate_lock);
}

/* A serving thread's request is over. */
static void
run_gate_leave(
	struct cl_run *run)
{
	(void)pthread_mutex_lock(&run->gate_lock);
	run->serving_now--;
	(void)pthread_cond_broadcast(&run->gate_idle);
	(void)pthread_mutex_unlock(&run->gate_lock);
}

/* 1 while the account's threads are to do nothing. */
static int
run_quiet(
	struct cl_run *run)
{
	int quiet;

	(void)pthread_mutex_lock(&run->gate_lock);
	quiet = run->quiet;
	(void)pthread_mutex_unlock(&run->gate_lock);

	return quiet;
}

/* A sender about to work: 0 while it is to do nothing. */
static int
run_send_enter(
	struct cl_run *run)
{
	int allowed;

	allowed = 0;
	(void)pthread_mutex_lock(&run->gate_lock);
	if (run->quiet == 0) {
		run->sending_now++;
		allowed = 1;
	}
	(void)pthread_mutex_unlock(&run->gate_lock);

	return allowed;
}

/* A sender's work is over; says whether it is to do nothing now. */
static int
run_send_leave(
	struct cl_run *run)
{
	int quiet;

	(void)pthread_mutex_lock(&run->gate_lock);
	run->sending_now--;
	quiet = run->quiet;
	(void)pthread_cond_broadcast(&run->gate_idle);
	(void)pthread_mutex_unlock(&run->gate_lock);

	return quiet;
}

/* Says whether the table holds the id of the service's top. */
static int
run_root_known(
	struct ol_db *db,
	int *known)
{
	void *value;
	size_t length;
	int error;

	*known = 0;
	value = NULL;
	length = 0U;
	error = ol_db_get(db, "k/root", &value, &length);
	free(value);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	*known = 1;

	/* Succeeded: the top is known. */
	return 0;
}

/*
 * Asks the service for the id of its top and keeps it.  The daemon asks itself,
 * so that no file is ever made under a top that is not the service's.
 */
static int
run_root_ask(
	struct cl_run *run,
	struct ol_outcome *outcome)
{
	char id[1025];
	int error;

	memset(id, 0, sizeof(id));
	run->remote->root(run->remote_ctx, &run->round_line, id, outcome);
	if (outcome->kind != OL_DONE)
		return 0;
	if (id[0] == '\0') {
		outcome->kind = OL_BROKEN;
		return 0;
	}
	error = cl_run_commit_text(ol_worker_db(run->worker), "k/root", id);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return error;
	}

	/* Succeeded: the top is kept. */
	return 0;
}

/* Chooses the directory of the account's mount; one choice at a time. */
static int
run_place(
	struct cl_run *run)
{
	int error;

	(void)pthread_mutex_lock(&place_lock);
	error = run_place_locked(run);
	(void)pthread_mutex_unlock(&place_lock);

	return error;
}

/* Says in the account's status why its mount has no place; a table that fails is not the place's. */
static void
run_place_reason(
	struct cl_run *run,
	int error)
{
	const char *word;

	switch (error) {
	case ENOTDIR:
		word = "cloud_folder";
		break;
	case EACCES:
	case EPERM:
	case EROFS:
		word = "cloud_access";
		break;
	case ENOSPC:
	case EDQUOT:
		word = "disk";
		break;
	case EIO:
		word = "";
		break;
	default:
		word = "mount";
		break;
	}

	ol_worker_reason(run->worker, word);
}

/*
 * The directory kept in k/mount while it can still be used; else a new one,
 * kept in k/mount before the mount.  Both are in the folder of the mounts.
 */
static int
run_place_locked(
	struct cl_run *run)
{
	char folder[PATH_MAX];
	char path[PATH_MAX];
	int usable;
	int error;

	/* Nothing is mounted anywhere else when the folder cannot be used. */
	error = run_place_folder(folder);
	if (error != 0)
		return error;

	/* The place chosen before, else a free one. */
	error = run_place_kept(run, folder, path, &usable);
	if (error == 0 && usable == 0)
		error = run_place_fresh(run, folder, path);
	if (error != 0)
		return error;
	(void)pthread_mutex_lock(&run_lock);
	memcpy(run->mount_path, path, strlen(path) + 1U);
	(void)pthread_mutex_unlock(&run_lock);

	/* Succeeded: the mount's place is chosen. */
	return 0;
}

/*
 * Makes ~/Cloud usable as the folder of the mounts and gives its path.  It is
 * made for the user alone; one already there is used as it is, and anything
 * else at its name is left and refused.
 */
static int
run_place_folder(
	char folder[PATH_MAX])
{
	struct stat status;
	const char *home;
	int written;
	int result;

	/* The folder's path, in the user's home. */
	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return EINVAL;
	written = snprintf(folder, PATH_MAX, "%s/%s", home, RUN_CLOUD_FOLDER);
	if (written < 0 || written >= PATH_MAX)
		return ENAMETOOLONG;

	/* Nothing there: made. */
	result = lstat(folder, &status);
	if (result != 0) {
		if (errno != ENOENT)
			return errno;
		result = mkdir(folder, 0700);
		if (result != 0 && errno != EEXIST)
			return errno;
		result = lstat(folder, &status);
		if (result != 0)
			return errno;
	}

	/* A directory of its own, never a link, that a mount's directory can be made in. */
	if (!S_ISDIR(status.st_mode))
		return ENOTDIR;
	result = access(folder, W_OK | X_OK);
	if (result != 0)
		return errno;

	/* Succeeded: the folder of the mounts. */
	return 0;
}

/*
 * The place kept in k/mount; usable says whether it can be used again.  One
 * outside the folder of the mounts is not used, and nothing there is touched.
 */
static int
run_place_kept(
	struct cl_run *run,
	const char *folder,
	char path[PATH_MAX],
	int *usable)
{
	void *value;
	size_t length;
	size_t above;
	int inside;
	int written;
	int error;

	*usable = 0;
	value = NULL;
	length = 0U;
	error = ol_db_get(ol_worker_db(run->worker), "k/mount", &value, &length);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	written = snprintf(path, PATH_MAX, "%s", (const char *)value);
	free(value);
	if (written <= 0 || written >= PATH_MAX)
		return 0;

	/* One outside the folder of the mounts is left as it is. */
	above = strlen(folder);
	inside = strncmp(path, folder, above);
	if (inside != 0 || path[above] != '/')
		return 0;
	error = run_place_try(run, path, 1);
	if (error == EEXIST)
		return 0;
	if (error != 0)
		return error;
	*usable = 1;

	/* Succeeded: the same place again. */
	return 0;
}

/* The first of "OneDrive", "OneDrive 2", ... in the folder that is free, kept. */
static int
run_place_fresh(
	struct cl_run *run,
	const char *folder,
	char path[PATH_MAX])
{
	const char *name;
	unsigned number;
	int written;
	int error;

	name = "OneDrive";
	if (run->service == KL_ONLINE_SERVICE_GOOGLE)
		name = "Google Drive";

	/* The numbers in turn until one is free. */
	for (number = 1U; number <= RUN_PLACES; number++) {
		if (number == 1U)
			written = snprintf(path, PATH_MAX, "%s/%s", folder, name);
		else
			written = snprintf(path, PATH_MAX, "%s/%s %u", folder, name, number);
		if (written < 0 || written >= PATH_MAX)
			return ENAMETOOLONG;
		error = run_place_try(run, path, 0);
		if (error == 0)
			break;
		if (error != EEXIST)
			return error;
	}
	if (number > RUN_PLACES)
		return EEXIST;
	error = cl_run_commit_text(ol_worker_db(run->worker), "k/mount", path);
	if (error != 0)
		return error;

	/* Succeeded: the new place is on the disk. */
	return 0;
}

/*
 * Makes path usable as the mount's directory: 0, EEXIST when it is taken, or an
 * errno.  kept: path was this account's before, and a mount left there by an
 * earlier daemon is taken over.
 */
static int
run_place_try(
	struct cl_run *run,
	const char *path,
	int kept)
{
	struct stat status;
	struct stat parent;
	char above[PATH_MAX];
	char *slash;
	int held;
	int result;
	int empty;
	int error;

	held = run_place_held(run, path);
	if (held != 0)
		return EEXIST;

	/* Nothing there: made. */
	result = lstat(path, &status);
	if (result != 0 && errno == ENOENT) {
		result = mkdir(path, 0500);
		if (result != 0)
			return errno;
		return 0;
	}

	/* A mount whose daemon is gone may refuse stat; the mount takes it over. */
	if (result != 0) {
		if (kept != 0)
			return 0;
		return EEXIST;
	}
	if (!S_ISDIR(status.st_mode))
		return EEXIST;

	/* Another file system than the parent's is a mount. */
	(void)snprintf(above, sizeof(above), "%s", path);
	slash = strrchr(above, '/');
	if (slash == NULL || slash == above)
		return EEXIST;
	*slash = '\0';
	result = stat(above, &parent);
	if (result != 0)
		return errno;
	if (status.st_dev != parent.st_dev) {
		if (kept != 0)
			return 0;
		return EEXIST;
	}

	/* A plain directory is used only when nothing is in it. */
	error = run_directory_empty(path, &empty);
	if (error != 0)
		return error;
	if (empty == 0)
		return EEXIST;

	/* Succeeded: an empty directory. */
	return 0;
}

/* Says whether another account of this daemon is at path. */
static int
run_place_held(
	const struct cl_run *run,
	const char *path)
{
	const struct cl_run *other;
	int held;

	held = 0;
	(void)pthread_mutex_lock(&run_lock);
	for (other = runs; other != NULL; other = other->next) {
		if (other != run && strcmp(other->mount_path, path) == 0)
			held = 1;
	}
	(void)pthread_mutex_unlock(&run_lock);

	return held;
}

/* Says whether a directory has no entry. */
static int
run_directory_empty(
	const char *path,
	int *empty)
{
	DIR *directory;
	struct dirent *entry;
	int dot;
	int dot_dot;
	int error;

	*empty = 0;
	directory = opendir(path);
	if (directory == NULL)
		return errno;
	for (;;) {
		errno = 0;
		entry = readdir(directory);
		if (entry == NULL)
			break;
		dot = strcmp(entry->d_name, ".");
		dot_dot = strcmp(entry->d_name, "..");
		if (dot != 0 && dot_dot != 0)
			break;
	}
	error = errno;
	(void)closedir(directory);
	if (entry != NULL)
		return 0;
	if (error != 0)
		return error;
	*empty = 1;

	/* Succeeded: nothing is in it. */
	return 0;
}

/*
 * The value that stays the same while the machine has not stopped, for the
 * store: kept in $XDG_RUNTIME_DIR, or one of this run only, which the store
 * takes as a machine that stopped.
 */
static const char *
run_boot_locked(void)
{
	const char *runtime;
	char path[PATH_MAX];
	char temporary[PATH_MAX];
	char value[RUN_BOOT_BYTES + 1U];
	ssize_t written;
	int descriptor;
	int status;
	int error;

	if (boot_value[0] != '\0')
		return boot_value;

	/* What an earlier daemon since the last start of the machine made. */
	runtime = getenv("XDG_RUNTIME_DIR");
	if (runtime == NULL || runtime[0] != '/') {
		run_boot_random(boot_value);
		return boot_value;
	}
	(void)snprintf(path, sizeof(path), "%s/cloudsync-boot", runtime);
	error = run_boot_read(path, boot_value);
	if (error == 0)
		return boot_value;

	/* A new one, put in place whole or not at all. */
	run_boot_random(value);
	(void)snprintf(temporary, sizeof(temporary), "%s/cloudsync-boot.XXXXXX", runtime);
	descriptor = mkstemp(temporary);
	if (descriptor < 0) {
		memcpy(boot_value, value, sizeof(boot_value));
		return boot_value;
	}
	written = write(descriptor, value, RUN_BOOT_BYTES);
	status = fsync(descriptor);
	(void)close(descriptor);
	if (written == (ssize_t)RUN_BOOT_BYTES && status == 0)
		status = link(temporary, path);
	(void)unlink(temporary);

	/* Another process may have made it first. */
	error = run_boot_read(path, boot_value);
	if (error != 0)
		memcpy(boot_value, value, sizeof(boot_value));

	return boot_value;
}

/* Reads the boot file: 32 characters, or an errno. */
static int
run_boot_read(
	const char *path,
	char value[RUN_BOOT_BYTES + 1U])
{
	char bytes[RUN_BOOT_BYTES + 1U];
	ssize_t got;
	size_t digits;
	int descriptor;

	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (descriptor < 0)
		return errno;
	got = read(descriptor, bytes, sizeof(bytes));
	(void)close(descriptor);
	if (got != (ssize_t)RUN_BOOT_BYTES)
		return EINVAL;
	bytes[RUN_BOOT_BYTES] = '\0';
	digits = strspn(bytes, "0123456789abcdef");
	if (digits != RUN_BOOT_BYTES)
		return EINVAL;
	memcpy(value, bytes, RUN_BOOT_BYTES + 1U);

	/* Succeeded: the value of this start of the machine. */
	return 0;
}

/* Makes 32 random hexadecimal characters. */
static void
run_boot_random(
	char value[RUN_BOOT_BYTES + 1U])
{
	static const char digits[] = "0123456789abcdef";
	unsigned char bytes[RUN_BOOT_BYTES / 2U];
	ssize_t got;
	size_t at;
	int descriptor;

	got = -1;
	descriptor = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (descriptor >= 0) {
		got = read(descriptor, bytes, sizeof(bytes));
		(void)close(descriptor);
	}

	/* Without the device, the time and the process still differ. */
	if (got != (ssize_t)sizeof(bytes)) {
		for (at = 0U; at < sizeof(bytes); at++)
			bytes[at] = (unsigned char)((ol_clock_ms() >> at) ^ (int64_t)getpid() ^ (int64_t)at);
	}
	for (at = 0U; at < sizeof(bytes); at++) {
		value[at * 2U] = digits[bytes[at] >> 4];
		value[at * 2U + 1U] = digits[bytes[at] & 15U];
	}
	value[RUN_BOOT_BYTES] = '\0';
}

/*
 * The folder the store's strays go into: the one made before, kept in the
 * table so that a later change of language uses it again, else
 * ~/Documents/<the name in the screen's language>.
 */
static int
run_rescue_folder(
	const struct cl_run *run,
	char *path,
	size_t room)
{
	const char *home;
	char name[NAME_MAX + 1U];
	void *value;
	size_t length;
	int written;
	int error;

	/* The folder made before. */
	value = NULL;
	length = 0U;
	error = ol_db_get(ol_worker_db(run->worker), RUN_RESCUE_KEY, &value, &length);
	if (error != 0 && error != ENOENT)
		return error;
	if (error == 0 && length > 1U && length < room && ((const char *)value)[0] == '/') {
		memcpy(path, value, length);
		path[length] = '\0';
		free(value);
		return 0;
	}
	free(value);

	/* A new name, not made until there is something to put in it. */
	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return EINVAL;
	run_rescue_name(run, name, sizeof(name));
	written = snprintf(path, room, "%s/Documents/%s", home, name);
	if (written < 0 || (size_t)written >= room)
		return ENAMETOOLONG;

	/* Succeeded: the folder's name. */
	return 0;
}

/* "<service> Recovered Files" in the language the screen shows. */
static void
run_rescue_name(
	const struct cl_run *run,
	char *name,
	size_t room)
{
	const char *service;

	service = "OneDrive";
	if (run->service == KL_ONLINE_SERVICE_GOOGLE)
		service = "Google Drive";

	(void)pthread_mutex_lock(&words_lock);
	(void)kl_tr_open("cloudsync", run_language_locked());
	(void)kl_tr_format(name, room, kl_tr("{1} Recovered Files"), service, (const char *)NULL);
	kl_tr_close();
	(void)pthread_mutex_unlock(&words_lock);
}

/* The desktop's language; English when it cannot be read. */
static const char *
run_language_locked(
	void)
{
	struct kl_settings *settings;
	const char *language;
	int setting;

	setting = 0;
	settings = kl_settings_open(NULL, "cloudsync");
	if (settings != NULL) {
		setting = kl_settings_get_int(settings, "ui.language", 0);
		kl_settings_close(settings);
	}
	language = kl_tr_language_code(setting);
	if (language == NULL)
		language = "en";

	/* Succeeded: the language's code. */
	return language;
}

/* The words of copies' names in the language the screen shows (struct cl_words). */
static void
run_word(
	void *context,
	enum cl_word which,
	char *out,
	size_t room)
{
	const char *word;

	(void)context;

	(void)pthread_mutex_lock(&words_lock);
	(void)kl_tr_open("cloudsync", run_language_locked());
	if (which == CL_WORD_CONFLICT)
		word = kl_tr("Conflict");
	else
		word = kl_tr("Restored");
	(void)snprintf(out, room, "%s", word);
	kl_tr_close();
	(void)pthread_mutex_unlock(&words_lock);
}

/* Whether a word is the conflict's in any of the desktop's languages. */
static int
run_is_conflict_word(
	void *context,
	const char *word,
	size_t length)
{
	const char *code;
	const char *text;
	int setting;
	int found;

	(void)context;

	found = 0;
	(void)pthread_mutex_lock(&words_lock);
	for (setting = 0; found == 0; setting++) {
		code = kl_tr_language_code(setting);
		if (code == NULL)
			break;
		(void)kl_tr_open("cloudsync", code);
		text = kl_tr("Conflict");
		if (strlen(text) == length && memcmp(text, word, length) == 0)
			found = 1;
		kl_tr_close();
	}
	(void)pthread_mutex_unlock(&words_lock);

	/* Succeeded: whether it is. */
	return found;
}

/*
 * Copies the files left without a record into the rescue folder; with none,
 * nothing is made.  Each one copied gets a "restored" row among the recent.
 */
static void
run_rescue_strays(
	struct cl_run *run)
{
	int quiet;

	/* Not while the account is being taken away: its files stay as counted. */
	(void)pthread_mutex_lock(&run->rescue_lock);
	quiet = run_quiet(run);
	if (quiet == 0)
		run_rescue_locked(run);
	(void)pthread_mutex_unlock(&run->rescue_lock);
}

/* The rescue itself; with the run's rescue_lock held. */
static void
run_rescue_locked(
	struct cl_run *run)
{
	char documents[PATH_MAX];
	char object[32];
	char name[32];
	char *slash;
	uint64_t *files;
	size_t count;
	size_t at;
	unsigned moved;
	int status;
	int left;
	int error;

	/* Nothing to restore: nothing made. */
	files = NULL;
	count = 0U;
	error = run_strays(run->store, &files, &count);
	if (error != 0 || count == 0U) {
		free(files);
		return;
	}

	/* The folder's parent (the store makes the folder itself), then its name kept. */
	(void)snprintf(documents, sizeof(documents), "%s", run->rescue);
	slash = strrchr(documents, '/');
	if (slash != NULL && slash != documents) {
		*slash = '\0';
		status = mkdir(documents, 0700);
		if (status != 0 && errno != EEXIST) {
			free(files);
			return;
		}
	}
	error = cl_run_commit_text(ol_worker_db(run->worker), RUN_RESCUE_KEY, run->rescue);
	if (error != 0) {
		free(files);
		return;
	}

	/* What could not be copied stays where it is, for a later try. */
	moved = 0U;
	(void)cl_store_rescue(run->store, run->senders[0].line.cancel, &moved);
	for (at = 0U; moved != 0U && at < count; at++) {
		left = run_stray_left(run->store, files[at]);
		if (left != 0)
			continue;
		(void)snprintf(object, sizeof(object), "rescue-%llu", (unsigned long long)files[at]);
		(void)snprintf(name, sizeof(name), "%016llx", (unsigned long long)files[at]);
		cl_account_lock(run->account);
		cl_account_record_recent(run->account, object, name, "restored", cl_account_wall_now(run->account));
		cl_account_unlock(run->account);
	}
	free(files);
}

/* The files without a record, one malloc'd list. */
static int
run_strays(
	struct cl_store *store,
	uint64_t **files,
	size_t *count)
{
	uint64_t *grown;
	uint64_t file;
	uint64_t size;
	size_t room;
	size_t at;
	int error;

	*files = NULL;
	*count = 0U;
	room = 0U;
	at = 0U;
	for (;;) {
		error = cl_store_strays(store, &at, &file, &size);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		if (*count == room) {
			room = room == 0U ? 16U : room * 2U;
			grown = realloc(*files, room * sizeof(*grown));
			if (grown == NULL)
				return ENOMEM;
			*files = grown;
		}
		(*files)[*count] = file;
		(*count)++;
	}

	/* Succeeded: every one. */
	return 0;
}

/* 1 while a file is still without a record. */
static int
run_stray_left(
	struct cl_store *store,
	uint64_t file)
{
	uint64_t stray;
	uint64_t size;
	size_t at;
	int error;

	at = 0U;
	for (;;) {
		error = cl_store_strays(store, &at, &stray, &size);
		if (error != 0)
			return 0;
		if (stray == file)
			return 1;
	}
}

/* A table found damaged stays so, in k/damaged, until the store has recovered from it. */
static int
run_damaged(
	struct cl_run *run)
{
	struct ol_db *db;
	void *value;
	size_t length;
	int error;

	db = ol_worker_db(run->worker);
	if (run->damaged == 0U) {
		value = NULL;
		length = 0U;
		error = ol_db_get(db, RUN_DAMAGED_KEY, &value, &length);
		free(value);
		if (error == ENOENT)
			return 0;
		if (error != 0)
			return error;
		run->damaged = 1U;
		return 0;
	}
	error = cl_run_commit_text(db, RUN_DAMAGED_KEY, "1");
	if (error != 0)
		return error;

	/* Succeeded: remembered past the daemon's own marker. */
	return 0;
}

/* The store has recovered; the damage is forgotten. */
static void
run_damage_done(
	struct cl_run *run)
{
	struct ol_batch *batch;
	int error;

	if (run->damaged == 0U)
		return;
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		return;
	error = ol_batch_delete(batch, RUN_DAMAGED_KEY);
	if (error == 0)
		error = ol_db_commit(ol_worker_db(run->worker), batch);
	ol_batch_free(batch);

	/* A failure keeps the mark, and the next start recovers as damaged once more. */
	if (error == 0)
		run->damaged = 0U;
}

/*
 * Starts the thread that wakes the account's so that a busy mount is tried
 * again; the account is shown as waiting until one succeeds.
 */
static int
run_mount_later(
	struct cl_run *run)
{
	int status;
	int error;

	if (run->retrying != 0)
		return 0;
	status = pipe(run->retry_pipe);
	if (status != 0) {
		run->retry_pipe[0] = -1;
		run->retry_pipe[1] = -1;
		return errno;
	}
	(void)fcntl(run->retry_pipe[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(run->retry_pipe[1], F_SETFD, FD_CLOEXEC);
	run->busy_since = ol_clock_ms();
	error = pthread_create(&run->retrier, NULL, run_retry, run);
	if (error != 0) {
		(void)close(run->retry_pipe[0]);
		(void)close(run->retry_pipe[1]);
		run->retry_pipe[0] = -1;
		run->retry_pipe[1] = -1;
		return error;
	}
	run->retrying = 1;

	/* Succeeded: tried again from the rounds. */
	return 0;
}

/* Ends the thread that retries the mount, if one runs. */
static void
run_retry_stop(
	struct cl_run *run)
{
	ssize_t written;
	int at;

	if (run->retrying == 0)
		return;
	do {
		written = write(run->retry_pipe[1], "", 1U);
	} while (written < 0 && errno == EINTR);
	(void)pthread_join(run->retrier, NULL);
	for (at = 0; at < 2; at++) {
		(void)close(run->retry_pipe[at]);
		run->retry_pipe[at] = -1;
	}
	run->retrying = 0;
}

/* Wakes the account's thread every little while, less often once it has been long. */
static void *
run_retry(
	void *argument)
{
	struct cl_run *run;
	struct pollfd polled;
	int64_t slow;
	int64_t wait;
	int64_t now;
	int ready;

	run = argument;
	slow = run_scaled(RUN_MOUNT_SLOW_AFTER_MS);
	for (;;) {
		now = ol_clock_ms();
		wait = run_scaled(RUN_MOUNT_RETRY_MS);
		if (now - run->busy_since > slow)
			wait = run_scaled(RUN_MOUNT_SLOW_MS);
		polled.fd = run->retry_pipe[0];
		polled.events = POLLIN;
		polled.revents = 0;
		ready = poll(&polled, 1U, (int)wait);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready != 0)
			break;
		ol_worker_wake(run->worker, NULL);
	}

	return NULL;
}

/* Takes the table's commits into the tree until the account stops. */
static void *
run_watch(
	void *argument)
{
	struct cl_run *run;

	run = argument;
	(void)cl_account_watch(run->account);

	return NULL;
}

/*
 * Sends the changes, a run of the queue at a time; a change goes to one of the
 * senders only, and any of them does the control's jobs.
 */
static void *
run_send(
	void *argument)
{
	struct run_sender *sender;
	struct cl_run *run;
	uint64_t generation;
	int64_t next_time;
	int64_t wait;
	int stopping;
	int paused;
	int allowed;
	int quiet;
	int again;
	int pending;
	int error;

	sender = argument;
	run = sender->run;
	cl_engine_set_line(&sender->line);

	for (;;) {
		stopping = portable_atomic_load(&run->stopping, PORTABLE_ACQUIRE);
		if (stopping != 0)
			break;

		/* Nothing while the account is being taken away. */
		allowed = run_send_enter(run);
		if (allowed == 0) {
			run_pause(run, RUN_SEND_PAUSED_MS);
			continue;
		}

		/* The count of wakes is read before the jobs, so that one added now wakes the wait. */
		generation = cl_account_send_gen(run->account);
		run_jobs(run, &sender->line);
		(void)run_send_leave(run);
		paused = ol_worker_paused(run->worker);
		if (paused != 0) {
			run_pause(run, RUN_SEND_PAUSED_MS);
			continue;
		}

		/* The gathering window of new changes passes while a stop need not wait for it. */
		error = cl_account_wait_sender(run->account, 0ULL, 0LL);
		if (error == ECANCELED)
			break;
		allowed = run_send_enter(run);
		if (allowed == 0)
			continue;

		/* One run of the queue; a cancel of the stop is not the end. */
		next_time = 0;
		again = 0;
		error = cl_engine_sender_step(run->account, &sender->line, &next_time, &again);
		quiet = run_send_leave(run);
		if (error == ECANCELED && quiet == 0)
			break;
		if (error == ECANCELED)
			continue;
		if (error != 0) {
			run_pause(run, RUN_SEND_ERROR_MS);
			continue;
		}
		pending = run_send_wake(run);
		if (again != 0)
			continue;

		/* Until a new change, the next time of one, or the next wake. */
		wait = RUN_SEND_IDLE_MS;
		if (next_time > 0) {
			wait = next_time - cl_account_mono_now(run->account);
			if (wait > RUN_SEND_IDLE_MS)
				wait = RUN_SEND_IDLE_MS;
		}
		if (pending != 0 && wait > RUN_WAKE_MS)
			wait = RUN_WAKE_MS;
		if (wait < RUN_SEND_LEAST_MS)
			wait = RUN_SEND_LEAST_MS;
		error = cl_account_wait_sender(run->account, generation, wait);
		if (error == ECANCELED)
			break;
	}

	cl_engine_set_line(NULL);
	return NULL;
}

/*
 * Keeps the account beside the sending: the progress the daemon shows, old
 * copies let go when the disk is short, and bytes not rescued yet tried again
 * every while and when the disk has more room.
 */
static void *
run_keep(
	void *argument)
{
	struct cl_run *run;
	struct run_batch batch;
	uint64_t free_then;
	uint64_t free_now;
	uint64_t freed;
	int64_t room_due;
	int64_t rescue_due;
	int64_t grown_due;
	int64_t now;
	int stopping;
	int quiet;
	int grown;
	int paused;

	run = argument;
	memset(&batch, 0, sizeof(batch));
	batch.percent = -1;
	batch.down_percent = -1;
	batch.both_percent = -1;
	ol_work_clear(&batch.work);
	now = ol_clock_ms();
	room_due = now + run_scaled(RUN_ROOM_MS);
	grown_due = now + run_scaled(RUN_GROWN_MS);

	/* What an earlier daemon left without a record. */
	free_then = run_disk_free(run->rescue);
	run_rescue_strays(run);
	rescue_due = ol_clock_ms() + run_scaled(RUN_RESCUE_MS);

	for (;;) {
		run_pause(run, (int)run_scaled(RUN_KEEP_MS));
		stopping = portable_atomic_load(&run->stopping, PORTABLE_ACQUIRE);
		if (stopping != 0)
			break;

		/* While the account is being taken away, the progress shown is the copy's. */
		quiet = run_quiet(run);
		if (quiet != 0)
			continue;
		run_progress(run, &batch);

		/* No file of the queue begins while the account is paused. */
		paused = ol_worker_paused(run->worker);
		(void)pthread_mutex_lock(&run_lock);
		if (run->unfetched == 0)
			cl_fetch_hold(run->fetch, paused);
		(void)pthread_mutex_unlock(&run_lock);

		/* Old copies no program uses, when the disk is short; written and waiting stay. */
		now = ol_clock_ms();
		if (now >= room_due) {
			freed = 0U;
			(void)cl_store_make_room(run->store, 0U, &freed);
			room_due = now + run_scaled(RUN_ROOM_MS);
		}

		/* The bytes not rescued: every while, and as soon as there is more room. */
		grown = 0;
		if (now >= grown_due) {
			free_now = run_disk_free(run->rescue);
			grown = free_now > free_then && free_now - free_then >= RUN_GROWN_BYTES;
			grown_due = now + run_scaled(RUN_GROWN_MS);
		}
		if (grown != 0 || now >= rescue_due) {
			free_then = run_disk_free(run->rescue);
			run_rescue_strays(run);
			rescue_due = ol_clock_ms() + run_scaled(RUN_RESCUE_MS);
		}
	}

	free(batch.uploads);
	return NULL;
}

/*
 * The changes under way, the files being fetched and the list of the service,
 * as the daemon shows them: how many changes were sent of how many, how many
 * bytes of them the service has, how many of the files asked for came and how
 * far a whole list is.  Told to the daemon when they change; the sent counts
 * start over once no change waits, the fetched ones once no file does.
 */
static void
run_progress(
	struct cl_run *run,
	struct run_batch *batch)
{
	struct cl_list_state list;
	struct cl_fetch_batch fetched;
	struct ol_work work;
	uint64_t confirmed;
	uint64_t done;
	uint64_t total;
	size_t at;
	int same;
	int error;

	/* Without memory the last told stays. */
	error = run_batch_look(run, batch);
	if (error != 0)
		return;

	/* The files asked for, before the account is locked: the fetcher has its own lock.  One being taken away is not looked at. */
	memset(&fetched, 0, sizeof(fetched));
	(void)pthread_mutex_lock(&run_lock);
	if (run->unfetched == 0)
		cl_fetch_batch(run->fetch, &fetched);
	(void)pthread_mutex_unlock(&run_lock);

	/* The bytes of the changes, and the list, as they stand together. */
	done = batch->finished;
	total = batch->finished;
	cl_account_lock(run->account);
	cl_engine_list(run->account, &list);
	for (at = 0U; at < batch->count; at++) {
		confirmed = cl_engine_confirmed(run->account, batch->uploads[at].seq);
		if (confirmed > batch->uploads[at].size)
			confirmed = batch->uploads[at].size;
		done += confirmed;
		total += batch->uploads[at].size;
	}
	cl_account_unlock(run->account);

	/* Once no change waits, the batch is over. */
	if (batch->count == 0U) {
		batch->finished = 0U;
		batch->files = 0U;
		batch->percent = -1;
		done = 0U;
		total = 0U;
	}

	/* The percent of the bytes sent, and of the ones fetched, until nothing of a way waits. */
	run_percent(done, total, &batch->percent);
	if (fetched.all == 0U)
		batch->down_percent = -1;
	run_percent(fetched.done, fetched.total, &batch->down_percent);

	/* The changes sent of all of the batch. */
	ol_work_clear(&work);
	if (batch->count != 0U) {
		work.up_files = (int64_t)batch->files;
		work.up_all = (int64_t)(batch->files + batch->count);
		work.up_percent = batch->percent;
	}

	/* The files that came of all asked for. */
	if (fetched.all != 0U) {
		work.down_files = (int64_t)fetched.files;
		work.down_all = (int64_t)fetched.all;
		work.down_percent = batch->down_percent;
	}

	/* The list, while a whole one is not through; a count past the last whole says nothing of it. */
	if (list.open != 0) {
		work.listing = 1;
		work.list_done = list.done;
		if (list.total >= 0 && list.done <= list.total)
			work.list_total = list.total;
		if (list.total < 0)
			work.first = 1;
	}

	/* Both together: of their bytes while both ways run, else of the one that does. */
	if (batch->count == 0U && fetched.all == 0U)
		batch->both_percent = -1;
	if (batch->count != 0U && fetched.all != 0U) {
		run_percent(done + fetched.done, total + fetched.total, &batch->both_percent);
		work.percent = batch->both_percent;
	} else if (fetched.all != 0U) {
		work.percent = work.down_percent;
	} else {
		work.percent = work.up_percent;
	}

	/* Whether a fetch has stopped for want of room. */
	(void)pthread_mutex_lock(&run_lock);
	work.no_room = run->no_room;
	(void)pthread_mutex_unlock(&run_lock);

	/* Nothing to tell while it all says what was told. */
	same = ol_work_equal(&work, &batch->work);
	if (batch->told != 0 &&
	    same != 0 &&
	    (int64_t)done == batch->done &&
	    (int64_t)total == batch->total)
		return;
	batch->done = (int64_t)done;
	batch->total = (int64_t)total;
	batch->work = work;
	batch->told = 1;
	ol_worker_work(run->worker, batch->done, batch->total, &batch->work);
}

/*
 * Raises the highest percent of a batch to that of done of total, which stays
 * below 100; without bytes it stays.
 */
static void
run_percent(
	uint64_t done,
	uint64_t total,
	int *highest)
{
	uint64_t percent;

	/* Nothing to take a part of. */
	if (total == 0U)
		return;
	percent = done * 100U / total;
	if (percent > 99U)
		percent = 99U;

	/* It does not go back within a batch. */
	if ((int)percent > *highest)
		*highest = (int)percent;
}

/*
 * The changes of the queue now: one that left it is counted as done, one that
 * is blocked leaves the batch.
 */
static int
run_batch_look(
	struct cl_run *run,
	struct run_batch *batch)
{
	struct ol_change change;
	uint64_t after;
	size_t kept;
	size_t at;
	int error;

	/* The changes of the batch are to be seen again in the queue. */
	for (at = 0U; at < batch->count; at++)
		batch->uploads[at].queued = 0;

	/* Every change, with or without bytes, unless it is stopped. */
	after = 0U;
	for (;;) {
		memset(&change, 0, sizeof(change));
		error = ol_queue_next(ol_worker_queue(run->worker), NULL, after, &change);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		after = change.seq;
		error = 0;
		if (change.state == OL_CHANGE_BLOCKED)
			run_batch_drop(batch, change.seq);
		else
			error = run_batch_put(batch, change.seq, change.payload_size);
		ol_change_clear(&change);
		if (error != 0)
			return error;
	}

	/* What left the queue is done. */
	kept = 0U;
	for (at = 0U; at < batch->count; at++) {
		if (batch->uploads[at].queued != 0) {
			batch->uploads[kept] = batch->uploads[at];
			kept++;
			continue;
		}
		batch->files++;
		batch->finished += batch->uploads[at].size;
	}
	batch->count = kept;

	/* Succeeded: the batch is what is under way now. */
	return 0;
}

/* Adds a change to the batch, or keeps its size up to date, and marks it seen. */
static int
run_batch_put(
	struct run_batch *batch,
	uint64_t seq,
	uint64_t size)
{
	struct run_upload *grown;
	size_t room;
	size_t at;

	/* A change already in the batch. */
	at = run_batch_find(batch, seq);
	if (at < batch->count && batch->uploads[at].seq == seq) {
		batch->uploads[at].size = size;
		batch->uploads[at].queued = 1;
		return 0;
	}

	/* Room for one more. */
	if (batch->count == batch->room) {
		room = batch->room == 0U ? 16U : batch->room * 2U;
		grown = realloc(batch->uploads, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		batch->uploads = grown;
		batch->room = room;
	}

	/* It goes in its place by seq; a stopped change taken up again returns to the middle. */
	memmove(&batch->uploads[at + 1U], &batch->uploads[at], (batch->count - at) * sizeof(*batch->uploads));
	batch->uploads[at].seq = seq;
	batch->uploads[at].size = size;
	batch->uploads[at].queued = 1;
	batch->count++;

	/* Succeeded: added. */
	return 0;
}

/* The place of a change in the batch: the first whose seq is not below it. */
static size_t
run_batch_find(
	const struct run_batch *batch,
	uint64_t seq)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Halves the part of the batch that may hold it. */
	low = 0U;
	high = batch->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (batch->uploads[middle].seq < seq)
			low = middle + 1U;
		else
			high = middle;
	}

	return low;
}

/* Takes a stopped change out of the batch; it counts neither as done nor as waiting. */
static void
run_batch_drop(
	struct run_batch *batch,
	uint64_t seq)
{
	size_t at;

	/* A change that was never in the batch leaves nothing to take. */
	at = run_batch_find(batch, seq);
	if (at == batch->count || batch->uploads[at].seq != seq)
		return;

	memmove(&batch->uploads[at], &batch->uploads[at + 1U], (batch->count - at - 1U) * sizeof(*batch->uploads));
	batch->count--;
}

/* The free bytes of the disk a folder is (or would be) on; 0 when unknown. */
static uint64_t
run_disk_free(
	const char *path)
{
	char above[PATH_MAX];
	struct statvfs status;
	char *slash;
	int result;

	/* The folder, or the nearest above it that exists. */
	(void)snprintf(above, sizeof(above), "%s", path);
	for (;;) {
		result = statvfs(above, &status);
		if (result == 0)
			return (uint64_t)status.f_bavail * (uint64_t)status.f_frsize;
		slash = strrchr(above, '/');
		if (slash == NULL || slash == above)
			return 0U;
		*slash = '\0';
	}
}

/* A time of the daemon's, faster under the tests. */
static int64_t
run_scaled(
	int64_t ms)
{
	int64_t scaled;

	scaled = ms / (int64_t)OL_DAEMON_TIME_DIV;
	if (scaled < RUN_LEAST_MS && OL_DAEMON_TIME_DIV > 1LL)
		scaled = RUN_LEAST_MS;

	/* Succeeded: the time to wait. */
	return scaled;
}

/*
 * Wakes the daemon's thread of the account when the queue's counts changed, so
 * that its status and what it received follow; not more often than every five
 * seconds.  Only a sender calls it, after its run: a change is not sent before
 * its gathering time.  Returns 1 while a wake is still owed.
 */
static int
run_send_wake(
	struct cl_run *run)
{
	size_t waiting;
	size_t blocked;
	int64_t now;
	int wake;
	int pending;

	waiting = 0U;
	blocked = 0U;
	ol_queue_counts(ol_worker_queue(run->worker), &waiting, &blocked);
	now = ol_clock_ms();
	wake = 0;
	(void)pthread_mutex_lock(&run->wake_lock);
	if (waiting != run->wake_waiting || blocked != run->wake_blocked)
		run->wake_pending = 1;
	run->wake_waiting = waiting;
	run->wake_blocked = blocked;
	if (run->wake_pending != 0 && (run->woke == 0 || now - run->woke >= RUN_WAKE_MS)) {
		run->woke = now;
		run->wake_pending = 0;
		wake = 1;
	}
	pending = run->wake_pending;
	(void)pthread_mutex_unlock(&run->wake_lock);
	if (wake != 0)
		ol_worker_wake(run->worker, "drive");

	/* Succeeded: told, or owed for later. */
	return pending;
}

/* Serves the mount's requests until the account ends or the mount is gone. */
static void *
run_serve(
	void *argument)
{
	struct cl_run *run;
	struct pollfd polled[2];
	int ready;
	int error;

	run = argument;
	polled[0].fd = userfs_session_descriptor(run->session);
	polled[0].events = POLLIN;
	polled[1].fd = run->stop_pipe[0];
	polled[1].events = POLLIN;

	for (;;) {
		polled[0].revents = 0;
		polled[1].revents = 0;
		ready = poll(polled, 2U, -1);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready < 0 || polled[1].revents != 0)
			break;
		if (polled[0].revents == 0)
			continue;

		/* One request; another thread may have taken it. */
		run_gate_enter(run);
		error = userfs_session_serve(run->session);
		run_gate_leave(run);
		if (error == 0 || error == EAGAIN || error == EINTR)
			continue;
		if (error == ENODEV) {
			portable_atomic_store(&run->gone, 1, PORTABLE_RELEASE);
			(void)pthread_mutex_lock(&run_lock);
			run->ready = 0;
			(void)pthread_mutex_unlock(&run_lock);
			ol_worker_wake(run->worker, NULL);
			break;
		}
		run_pause(run, RUN_SERVE_RETRY_MS);
	}

	return NULL;
}

/* Waits a while, or until the threads are told to end. */
static void
run_pause(
	const struct cl_run *run,
	int milliseconds)
{
	struct pollfd polled;

	polled.fd = run->stop_pipe[0];
	polled.events = POLLIN;
	polled.revents = 0;
	(void)poll(&polled, 1U, milliseconds);
}

/* Tells the kernel the service's space, at the first round and every ten minutes. */
static void
run_space(
	struct cl_run *run)
{
	struct ol_outcome outcome;
	struct userfs_space space;
	uint64_t total;
	uint64_t left;
	int64_t now;

	now = ol_clock_ms();
	if (run->space_told != 0 && now < run->space_due)
		return;
	run->space_due = now + RUN_SPACE_MS;

	memset(&outcome, 0, sizeof(outcome));
	outcome.reply.content_start = -1;
	outcome.reply.content_total = -1;
	total = 0U;
	left = 0U;
	run->remote->space(run->remote_ctx, &run->round_line, &total, &left, &outcome);
	if (outcome.kind != OL_DONE || total == 0U) {
		ol_outcome_clear(&outcome);
		return;
	}
	ol_outcome_clear(&outcome);

	/* A service without a limit says the most there is. */
	if (total > (uint64_t)INT64_MAX)
		total = (uint64_t)INT64_MAX;
	if (left > total)
		left = total;
	memset(&space, 0, sizeof(space));
	space.block_size = RUN_SPACE_BLOCK;
	space.blocks = total / RUN_SPACE_BLOCK;
	space.blocks_free = left / RUN_SPACE_BLOCK;
	space.nodes = RUN_SPACE_NODES;
	space.nodes_free = RUN_SPACE_NODES;
	(void)userfs_space(run->session, &space);
	run->space_told = 1;
}

/*
 * Refuses while the mount's directory is still another file system: a program
 * uses it, so it stayed mounted when the daemon let it go.  path is set to the
 * directory to remove, or "".
 */
static int
run_forget_mount(
	struct ol_db *db,
	char path[PATH_MAX])
{
	struct stat status;
	struct stat parent;
	char above[PATH_MAX];
	char *slash;
	void *value;
	size_t length;
	int written;
	int result;
	int error;

	path[0] = '\0';
	value = NULL;
	length = 0U;
	error = ol_db_get(db, "k/mount", &value, &length);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return EBUSY;
	written = snprintf(path, PATH_MAX, "%s", (const char *)value);
	free(value);
	slash = strrchr(path, '/');
	if (written <= 0 || written >= PATH_MAX || slash == NULL || slash == path) {
		path[0] = '\0';
		return 0;
	}

	result = lstat(path, &status);
	if (result != 0 && errno == ENOENT) {
		path[0] = '\0';
		return 0;
	}
	if (result != 0)
		return EBUSY;
	(void)snprintf(above, sizeof(above), "%.*s", (int)(slash - path), path);
	result = stat(above, &parent);
	if (result != 0 || status.st_dev != parent.st_dev)
		return EBUSY;

	/* Succeeded: an ordinary directory, no longer mounted. */
	return 0;
}

/* Queue function: the engine's, which needs no account. */
static unsigned
run_ops_how(
	void *context,
	const struct ol_change *change)
{
	const struct ol_queue_ops *engine;
	unsigned how;

	engine = cl_engine_queue_ops();
	how = engine->how(run_published(context), change);

	return how;
}

/* Queue function: sends a change; nothing is sent while paused or unmounted. */
static void
run_ops_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	const struct ol_queue_ops *engine;
	struct cl_account *account;
	int paused;

	account = run_published(context);
	paused = ol_worker_paused(context);
	if (account == NULL || paused != 0) {
		outcome->kind = OL_CANCELLED;
		return;
	}
	engine = cl_engine_queue_ops();
	engine->send(account, change, item, length, settle, outcome);
}

/* Queue function: asks whether a change reached the service. */
static unsigned
run_ops_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	const struct ol_queue_ops *engine;
	struct cl_account *account;
	unsigned probed;
	int paused;

	account = run_published(context);
	paused = ol_worker_paused(context);
	if (account == NULL || paused != 0) {
		outcome->kind = OL_CANCELLED;
		return OL_PROBE_LATER;
	}
	engine = cl_engine_queue_ops();
	probed = engine->probe(account, change, settle, outcome);

	return probed;
}

/* Queue function: the object as the service has it. */
static void
run_ops_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	const struct ol_queue_ops *engine;
	struct cl_account *account;
	int paused;

	account = run_published(context);
	paused = ol_worker_paused(context);
	if (account == NULL || paused != 0) {
		outcome->kind = OL_CANCELLED;
		return;
	}
	engine = cl_engine_queue_ops();
	engine->now(account, change, settle, outcome);
}

/* Queue function: whether the change is in the service's object already. */
static int
run_ops_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	const struct ol_queue_ops *engine;
	struct cl_account *account;
	int same;

	account = run_published(context);
	if (account == NULL)
		return 0;
	engine = cl_engine_queue_ops();
	same = engine->same(account, change, settle);

	return same;
}

/* Queue function: two writers of one thing. */
static unsigned
run_ops_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	const struct ol_queue_ops *engine;
	struct cl_account *account;
	unsigned resolved;

	account = run_published(context);
	if (account == NULL)
		return OL_CONFLICT_BLOCK;
	engine = cl_engine_queue_ops();
	resolved = engine->conflict(account, change, settle, outcome);

	return resolved;
}

/* Queue function: the engine's, which needs no account. */
static int
run_ops_join(
	void *context,
	struct ol_change *earlier,
	const struct ol_change *later)
{
	const struct ol_queue_ops *engine;
	int joined;

	engine = cl_engine_queue_ops();
	joined = engine->join(run_published(context), earlier, later);

	return joined;
}

/* Queue function: the earlier change to wait for; all wait while unmounted. */
static uint64_t
run_ops_waits(
	void *context,
	const struct ol_change *change)
{
	const struct ol_queue_ops *engine;
	uint64_t seq;

	engine = cl_engine_queue_ops();
	seq = engine->waits(run_published(context), change);

	return seq;
}

/* What the control may see of a run. */
static void
run_view(
	struct cl_run *run,
	struct cl_run_view *view)
{
	view->account = run->account;
	view->mount = run->mount;

	/* The fetches, not even looked at while they are closed: a hold closes them without the list's lock. */
	view->fetch = NULL;
	(void)pthread_mutex_lock(&run_lock);
	if (run->unfetched == 0)
		view->fetch = run->fetch;
	(void)pthread_mutex_unlock(&run_lock);
	view->store = run->store;
	view->queue = ol_worker_queue(run->worker);
	view->id = run->id;
	view->path = run->mount_path;
	view->run = run;
	view->paused = ol_worker_paused(run->worker);
}

/* Reports 1 while a call of the stream's may use the account; run_lock is held. */
static int
run_stream_usable(
	const struct cl_run *run)
{
	/* A mounted account whose fetches are not closed; one being taken away is still read. */
	if (run->ready == 0)
		return 0;
	if (run->unfetched != 0)
		return 0;

	return 1;
}

/* Gives back one use of a run and tells who waits for none; run_lock is held. */
static void
run_users_done_locked(
	struct cl_run *run)
{
	run->users--;
	if (run->users == 0U)
		(void)pthread_cond_broadcast(&run_idle);
}

/* Cancels the stream's calls of an account that ends, so that the wait for them is short; run_lock is held. */
static void
run_streams_stop_locked(
	const struct cl_run *run)
{
	struct cl_run_stream *use;

	for (use = run_streams; use != NULL; use = use->next) {
		if (use->view.run != run)
			continue;
		use->ended = 1;
		ol_cancel_set(use->line.cancel);
	}
}

/* Does the jobs waiting, one after another, on a sending thread. */
static void
run_jobs(
	struct cl_run *run,
	struct cl_line *line)
{
	struct run_work work;
	struct cl_run_view view;

	for (;;) {
		(void)pthread_mutex_lock(&run_lock);
		if (run->job_count == 0U) {
			(void)pthread_mutex_unlock(&run_lock);
			break;
		}
		work = run->jobs[0];
		run->job_count--;
		memmove(&run->jobs[0], &run->jobs[1], run->job_count * sizeof(run->jobs[0]));
		(void)pthread_mutex_unlock(&run_lock);
		run_view(run, &view);
		work.job(work.context, &view, line);
	}
}

/* Gives the jobs never done back to their owners, to free. */
static void
run_drop_jobs(
	struct cl_run *run)
{
	unsigned at;

	for (at = 0U; at < run->job_count; at++)
		run->jobs[at].job(run->jobs[at].context, NULL, NULL);
	run->job_count = 0U;
}

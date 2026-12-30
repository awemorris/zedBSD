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
 * rounds, end), one that sends the changes, one that takes the table's commits
 * into the tree, and four that serve the mount.  run_lock guards the list of
 * runs and nothing else; it is innermost, and nothing is called while it is
 * held.
 */

#include "userland/desktop/cloudsync/run.h"

#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/engine.h"
#include "userland/desktop/cloudsync/fetch.h"
#include "userland/desktop/cloudsync/gdrive.h"
#include "userland/desktop/cloudsync/mount.h"
#include "userland/desktop/cloudsync/onedrive.h"
#include "userland/desktop/cloudsync/remote.h"
#include "userland/desktop/cloudsync/store.h"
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
#include <unistd.h>

#define RUN_SERVERS		4
#define RUN_FETCH_LINES		3
#define RUN_PLACES		99U		/* "OneDrive" to "OneDrive 99" */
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

/* The table's key of the folder the store's strays are copied into, once made. */
#define RUN_RESCUE_KEY		"k/rescue"

/* The most accounts cl_run_each takes at once. */
#define RUN_EACH_MAX		32U

/* Work of the control's waiting for an account's sending thread. */
struct run_work {
	void (*job)(void *context, struct cl_run_view *view, struct cl_line *line);
	void *context;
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
	unsigned damaged;			/* what the daemon said at begin, for the store */

	/* The service. */
	struct cl_onedrive *onedrive;
	struct cl_gdrive *gdrive;
	const struct cl_remote *remote;
	void *remote_ctx;

	/* The lines: the account's thread, the fetches, the sender. */
	struct cl_line round_line;
	struct cl_line fetch_lines[RUN_FETCH_LINES];
	struct cl_line send_line;

	/* The account, as far as it is put together. */
	int assembled;				/* 1: the account is mounted */
	struct cl_account *account;
	struct cl_account *published;		/* guarded by run_lock: what the queue's functions get */
	struct cl_mount *mount;
	struct userfs_session *session;
	struct cl_store *store;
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
	pthread_t sender;
	pthread_t servers[RUN_SERVERS];
	int watching;
	int sending;
	int serving;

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
static pthread_mutex_t place_lock = PTHREAD_MUTEX_INITIALIZER;	/* one place chosen at a time; before run_lock */
static pthread_mutex_t words_lock = PTHREAD_MUTEX_INITIALIZER;	/* the catalogs are the process's: one thread at a time; taken last */
static char boot_value[RUN_BOOT_BYTES + 1U];	/* guarded by place_lock; "" until read */

static struct cl_run *run_find(struct ol_worker *worker);
static void run_view(struct cl_run *run, struct cl_run_view *view);
static void run_jobs(struct cl_run *run);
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
static int run_commit_text(struct ol_db *db, const char *key, const char *text);
static int run_place(struct cl_run *run);
static int run_place_locked(struct cl_run *run);
static int run_place_kept(struct cl_run *run, char path[PATH_MAX], int *usable);
static int run_place_fresh(struct cl_run *run, char path[PATH_MAX]);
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
static void *run_watch(void *argument);
static void *run_send(void *argument);
static void run_send_wake(struct cl_run *run, size_t *waiting, size_t *blocked, int64_t *woke, int *pending);
static void *run_serve(void *argument);
static void run_pause(const struct cl_run *run, int milliseconds);
static void run_space(struct cl_run *run);
static int run_forget_table(struct ol_db *db);
static int run_forget_files(const char *directory, const char *name);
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
	if (known == 0)
		return 0;

	/* The rest of the account. */
	error = run_assemble(run);
	if (error != 0) {
		run_close(run);
		return error;
	}

	/* Succeeded: the account is mounted. */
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

	/* The first round that learns the top's id mounts the account. */
	if (run->assembled == 0) {
		error = run_root_ask(run, outcome);
		if (error != 0 || outcome->kind != OL_DONE) {
			errno = error;
			return;
		}
		error = run_assemble(run);
		if (error != 0) {
			outcome->kind = OL_FAILED;
			errno = EIO;
			return;
		}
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
 * Says whether the account's directory may be removed: 0 only when nothing of
 * the user's is only here and no program uses the mount, else EBUSY.
 */
int
cl_run_forget(
	struct ol_worker *worker)
{
	struct ol_db *db;
	const char *directory;
	char path[PATH_MAX];
	int error;

	db = ol_worker_db(worker);
	directory = ol_worker_directory(worker);
	if (db == NULL || directory == NULL)
		return EBUSY;

	/* A change not sent yet, or a write not finished. */
	error = run_forget_table(db);
	if (error != 0)
		return error;

	/* Bytes a program wrote, or bytes to send. */
	error = run_forget_files(directory, "edit");
	if (error != 0)
		return error;
	error = run_forget_files(directory, "payload");
	if (error != 0)
		return error;

	/* A mount some program still uses. */
	error = run_forget_mount(db, path);
	if (error != 0)
		return error;

	/* The empty directory of the mount goes with the account. */
	if (path[0] != '\0')
		(void)rmdir(path);

	/* Succeeded: nothing would be lost. */
	return 0;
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

/* Makes a run with its service and lines, and puts it into the list. */
static int
run_open(
	struct ol_worker *worker,
	struct cl_run **run)
{
	const struct ol_account *account;
	struct cl_run *made;
	int at;
	int error;

	/* A session is what every call of the service goes through. */
	account = ol_worker_account(worker);
	if (account == NULL || ol_worker_session(worker) == NULL)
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

	/* The service and the lines; the daemon's thread keeps its own connection. */
	error = run_open_service(made);
	for (at = 0; at < RUN_FETCH_LINES && error == 0; at++)
		error = run_open_line(made, &made->fetch_lines[at]);
	if (error == 0)
		error = run_open_line(made, &made->send_line);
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
	run_disassemble(run);
	cl_engine_set_line(NULL);
	for (at = 0; at < RUN_FETCH_LINES; at++)
		run_close_line(&run->fetch_lines[at]);
	run_close_line(&run->send_line);
	if (run->onedrive != NULL)
		cl_onedrive_close(run->onedrive);
	if (run->gdrive != NULL)
		cl_gdrive_close(run->gdrive);
	free(run);
}

/* Mounts the account, or leaves nothing of it. */
static int
run_assemble(
	struct cl_run *run)
{
	int error;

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
	struct cl_account_options account_options;
	struct cl_store_options store_options;
	struct userfs_options session_options;
	struct cl_fetch_options fetch_options;
	struct ol_db *db;
	const char *directory;
	int error;

	db = ol_worker_db(run->worker);
	directory = ol_worker_directory(run->worker);

	/* The account and the mount's state; the mount sets the account's hooks. */
	memset(&account_options, 0, sizeof(account_options));
	account_options.db = db;
	account_options.directory = directory;
	account_options.remote = run->remote;
	account_options.remote_ctx = run->remote_ctx;
	account_options.words.text = run_word;
	account_options.words.is_conflict = run_is_conflict_word;
	error = cl_account_open(&account_options, &run->account);
	if (error != 0)
		return error;
	error = cl_mount_new(run->account, &run->mount);
	if (error != 0)
		return error;

	/*
	 * The mount before the store: a file an earlier daemon handed over and
	 * a program still holds keeps the directory in use, and then nothing of
	 * the store is read or changed.
	 */
	error = run_place(run);
	if (error != 0)
		return error;
	memset(&session_options, 0, sizeof(session_options));
	session_options.directory = run->mount_path;
	session_options.name = "onedrive";
	if (run->service == KL_ONLINE_SERVICE_GOOGLE)
		session_options.name = "google-drive";
	session_options.wait_seconds = RUN_MOUNT_WAIT_SECONDS;
	error = userfs_session_open(&session_options, cl_mount_operations(), run->mount, &run->session);
	if (error != 0)
		return error;

	/* The store, and what a daemon before left in it. */
	error = run_rescue_folder(run, run->rescue, sizeof(run->rescue));
	if (error != 0)
		return error;
	(void)pthread_mutex_lock(&place_lock);
	(void)snprintf(run->boot, sizeof(run->boot), "%s", run_boot_locked());
	(void)pthread_mutex_unlock(&place_lock);
	memset(&store_options, 0, sizeof(store_options));
	store_options.db = db;
	store_options.directory = directory;
	store_options.rescue = run->rescue;
	store_options.boot = run->boot;
	store_options.damaged = run->damaged;
	cl_mount_store_options(run->account, &store_options);
	error = cl_store_open(&store_options, &run->store);
	if (error != 0)
		return error;
	error = cl_store_recover(run->store, cl_mount_restored, run->mount);
	if (error != 0)
		return error;
	error = cl_account_attach(run->account, ol_worker_queue(run->worker), run->store);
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
	error = pthread_create(&run->sender, NULL, run_send, run);
	if (error != 0)
		return error;
	run->sending = 1;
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

	/* Nothing new finds it, and the calls of the control's under way end. */
	(void)pthread_mutex_lock(&run_lock);
	run->ready = 0;
	run->published = NULL;
	while (run->users > 0U)
		(void)pthread_cond_wait(&run_idle, &run_lock);
	(void)pthread_mutex_unlock(&run_lock);

	/* Every call on the way ends, and every thread is told. */
	portable_atomic_store(&run->stopping, 1, PORTABLE_RELEASE);
	for (at = 0; at < RUN_FETCH_LINES; at++)
		ol_cancel_set(run->fetch_lines[at].cancel);
	ol_cancel_set(run->send_line.cancel);
	if (run->account != NULL)
		cl_account_stop(run->account);
	if (run->stop_pipe[1] >= 0) {
		do {
			written = write(run->stop_pipe[1], "", 1U);
		} while (written < 0 && errno == EINTR);
	}

	/* The threads end before what they use is closed. */
	if (run->sending != 0)
		(void)pthread_join(run->sender, NULL);
	run->sending = 0;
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
	ol_cancel_reset(run->send_line.cancel);
	portable_atomic_store(&run->stopping, 0, PORTABLE_RELEASE);
	run->assembled = 0;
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
	error = run_commit_text(ol_worker_db(run->worker), "k/root", id);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return error;
	}

	/* Succeeded: the top is kept. */
	return 0;
}

/* Commits one text value. */
static int
run_commit_text(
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

/*
 * The directory kept in k/mount while it can still be used; else a new one,
 * kept in k/mount before the mount.
 */
static int
run_place_locked(
	struct cl_run *run)
{
	char path[PATH_MAX];
	int usable;
	int error;

	/* The place chosen before, else a free one. */
	error = run_place_kept(run, path, &usable);
	if (error == 0 && usable == 0)
		error = run_place_fresh(run, path);
	if (error != 0)
		return error;
	(void)pthread_mutex_lock(&run_lock);
	memcpy(run->mount_path, path, strlen(path) + 1U);
	(void)pthread_mutex_unlock(&run_lock);

	/* Succeeded: the mount's place is chosen. */
	return 0;
}

/* The place kept in k/mount; usable says whether it can be used again. */
static int
run_place_kept(
	struct cl_run *run,
	char path[PATH_MAX],
	int *usable)
{
	void *value;
	size_t length;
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
	if (written <= 0 || written >= PATH_MAX || path[0] != '/')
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

/* The first of "OneDrive", "OneDrive 2", ... in the home that is free, kept. */
static int
run_place_fresh(
	struct cl_run *run,
	char path[PATH_MAX])
{
	const char *home;
	const char *name;
	unsigned number;
	int written;
	int error;

	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return EINVAL;
	name = "OneDrive";
	if (run->service == KL_ONLINE_SERVICE_GOOGLE)
		name = "Google Drive";

	/* The numbers in turn until one is free. */
	for (number = 1U; number <= RUN_PLACES; number++) {
		if (number == 1U)
			written = snprintf(path, PATH_MAX, "%s/%s", home, name);
		else
			written = snprintf(path, PATH_MAX, "%s/%s %u", home, name, number);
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
	error = run_commit_text(ol_worker_db(run->worker), "k/mount", path);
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
 * Copies the files an earlier daemon left without a record into the rescue
 * folder; with none, nothing is made.  On the sending thread.
 */
static void
run_rescue_strays(
	struct cl_run *run)
{
	char documents[PATH_MAX];
	char *slash;
	uint64_t file;
	uint64_t size;
	size_t at;
	unsigned moved;
	int status;
	int error;

	/* Nothing to restore: nothing made. */
	at = 0U;
	error = cl_store_strays(run->store, &at, &file, &size);
	if (error != 0)
		return;

	/* The folder's parent (the store makes the folder itself), then its name kept. */
	(void)snprintf(documents, sizeof(documents), "%s", run->rescue);
	slash = strrchr(documents, '/');
	if (slash != NULL && slash != documents) {
		*slash = '\0';
		status = mkdir(documents, 0700);
		if (status != 0 && errno != EEXIST)
			return;
	}
	error = run_commit_text(ol_worker_db(run->worker), RUN_RESCUE_KEY, run->rescue);
	if (error != 0)
		return;

	/* What could not be copied stays where it is. */
	moved = 0U;
	(void)cl_store_rescue(run->store, run->send_line.cancel, &moved);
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
 * Sends the changes, a run of the queue at a time, and copies out the store's
 * strays first.
 */
static void *
run_send(
	void *argument)
{
	struct cl_run *run;
	uint64_t generation;
	size_t waiting;
	size_t blocked;
	int64_t next_time;
	int64_t woke;
	int64_t wait;
	int stopping;
	int paused;
	int again;
	int pending;
	int error;

	run = argument;
	cl_engine_set_line(&run->send_line);
	run_rescue_strays(run);
	ol_queue_counts(ol_worker_queue(run->worker), &waiting, &blocked);
	woke = 0;
	pending = 0;

	for (;;) {
		stopping = portable_atomic_load(&run->stopping, PORTABLE_ACQUIRE);
		if (stopping != 0)
			break;

		/* The count of wakes is read before the jobs, so that one added now wakes the wait. */
		generation = cl_account_send_gen(run->account);
		run_jobs(run);
		paused = ol_worker_paused(run->worker);
		if (paused != 0) {
			run_pause(run, RUN_SEND_PAUSED_MS);
			continue;
		}

		/* One run of the queue. */
		next_time = 0;
		again = 0;
		error = cl_engine_sender_step(run->account, &run->send_line, &next_time, &again);
		if (error == ECANCELED)
			break;
		if (error != 0) {
			run_pause(run, RUN_SEND_ERROR_MS);
			continue;
		}
		run_send_wake(run, &waiting, &blocked, &woke, &pending);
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
 * Wakes the daemon's thread of the account when the queue's counts changed, so
 * that its status and what it received follow; not more often than every five
 * seconds.
 */
static void
run_send_wake(
	struct cl_run *run,
	size_t *waiting,
	size_t *blocked,
	int64_t *woke,
	int *pending)
{
	size_t now_waiting;
	size_t now_blocked;
	int64_t now;

	now_waiting = 0U;
	now_blocked = 0U;
	ol_queue_counts(ol_worker_queue(run->worker), &now_waiting, &now_blocked);
	if (now_waiting != *waiting || now_blocked != *blocked)
		*pending = 1;
	*waiting = now_waiting;
	*blocked = now_blocked;
	if (*pending == 0)
		return;
	now = ol_clock_ms();
	if (*woke != 0 && now - *woke < RUN_WAKE_MS)
		return;
	*woke = now;
	*pending = 0;
	ol_worker_wake(run->worker, "drive");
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
		error = userfs_session_serve(run->session);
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

/* Refuses while a change waits to be sent or a write is not finished. */
static int
run_forget_table(
	struct ol_db *db)
{
	char key[OL_DB_KEY_MAX + 1U];
	int error;

	error = ol_db_next(db, "q/", NULL, key, sizeof(key));
	if (error != ENOENT)
		return EBUSY;
	error = ol_db_next(db, "k/w/", NULL, key, sizeof(key));
	if (error != ENOENT)
		return EBUSY;

	/* Succeeded: nothing waits. */
	return 0;
}

/* Refuses while the directory <account>/name holds anything, or cannot be read. */
static int
run_forget_files(
	const char *directory,
	const char *name)
{
	char path[PATH_MAX];
	struct stat status;
	int written;
	int result;
	int empty;
	int error;

	written = snprintf(path, sizeof(path), "%s/%s", directory, name);
	if (written < 0 || (size_t)written >= sizeof(path))
		return EBUSY;
	result = lstat(path, &status);
	if (result != 0 && errno == ENOENT)
		return 0;
	if (result != 0)
		return EBUSY;
	error = run_directory_empty(path, &empty);
	if (error != 0 || empty == 0)
		return EBUSY;

	/* Succeeded: it is empty. */
	return 0;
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
	view->fetch = run->fetch;
	view->store = run->store;
	view->queue = ol_worker_queue(run->worker);
	view->id = run->id;
	view->path = run->mount_path;
	view->run = run;
}

/* Does the jobs waiting, one after another, on the sending thread. */
static void
run_jobs(
	struct cl_run *run)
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
		work.job(work.context, &view, &run->send_line);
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

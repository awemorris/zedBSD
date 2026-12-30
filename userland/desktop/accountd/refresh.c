/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Store-side worker job scheduling, coalescing and result ingestion (state.h).
 *
 * Handles OAuth token refreshes (ACP_OP_JOB_REFRESH), Apple rejected-password
 * re-verifications (ACP_OP_JOB_PASSWORD), Apple password sign-ins
 * (ACP_OP_JOB_PASSWORD) and sign-ins on a service's page
 * (ACP_OP_JOB_SIGN_IN, which also hands back the page to open).  At most one
 * refresh or re-verification job runs or waits per account (concurrent token requests coalesce onto it), and at most
 * one sign-in job runs per user (a new sign-in cancels any earlier one).
 * Across the whole daemon at most AC_JOBS_MAX (8) jobs run at once and at most
 * AC_JOBS_USER_MAX (4) per user; additional jobs wait in a FIFO queue of up to
 * AC_JOBS_QUEUE_MAX (64) entries, beyond which new jobs fail with
 * KL_ONLINE_SERVER (retry_after 60).
 *
 * When a worker finishes a refresh or Apple re-check, the store verifies that
 * the user's file and the account's version still match the state captured
 * when the job started.  If either changed, the worker's result is discarded
 * and every waiting request is re-evaluated from the beginning.  Otherwise,
 * any rotated refresh token is saved to the user's file BEFORE the access
 * token is cached and handed to waiting clients.
 */

#include "keep.h"
#include "ops.h"
#include "privsep.h"
#include "protocol.h"
#include "state.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include <keiland/keiland_online_account.h>

/* Time limit handed to the worker parent for one refresh job, in seconds. */
#define AC_REFRESH_TIMEOUT_SEC	60U

/*
 * Time limit for a sign-in on a page, in seconds: longer than the worker's own
 * wait for the browser, the token exchange and the profile page together, so
 * that the worker reports a late user itself.
 */
#define AC_SIGN_IN_TIMEOUT_SEC	970U

/* Poll retry delay when the store-to-net channel temporarily returns EAGAIN. */
#define AC_RETRY_SEND_MS	100

/* Purpose of one worker job tracked by the store. */
enum ac_job_kind {
	AC_JOB_KIND_REFRESH,
	AC_JOB_KIND_APPLE_CHECK,
	AC_JOB_KIND_APPLE_SIGN_IN,
	AC_JOB_KIND_PAGE_SIGN_IN
};

/* Lifecycle state of one worker job entry. */
enum ac_job_state {
	AC_JOB_QUEUED,
	AC_JOB_RUNNING
};

/*
 * One client request waiting for a worker job to finish.  Stored on the job's
 * linked list until answered, cancelled or dropped on disconnect.
 */
struct ac_waiter {
	struct ac_connection *connection;
	uint32_t request;
	char id[ACP_ID_LEN + 1U];
	uint32_t use;
	uint64_t rejected;
	struct ac_waiter *next;
};

/*
 * One worker job tracked by the store (OAuth refresh, Apple password check,
 * Apple sign-in or sign-in on a page).  Running jobs own their non-blocking job socket and
 * outgoing/incoming frame buffers; sign-in jobs hold the password only while
 * queued.  All secret-bearing buffers are wiped before release.
 */
struct ac_refresh_job {
	enum ac_job_kind kind;
	enum ac_job_state state;
	uint32_t serial;
	uid_t uid;
	char account_id[ACP_ID_LEN + 1U];
	int has_target_id;
	uint32_t sign_in_uses;
	char address[ACP_ADDRESS_MAX + 1U];
	char subject[ACP_SUBJECT_MAX + 1U];
	char *password;
	size_t password_length;
	unsigned service;		/* of a sign-in on a page */
	char page[ACP_PAGE_MAX + 1U];	/* what the browser is shown at its end */
	int opened;			/* 1 once the page's URL was handed to the client */
	uint64_t live_generation;
	uint32_t account_version;
	int for_rejected;
	int descriptor;
	unsigned char *out_buf;
	size_t out_length;
	size_t out_sent;
	unsigned char *in_buf;
	size_t in_have;
	struct ac_waiter *waiters;
	struct ac_waiter *waiters_tail;
	struct ac_refresh_job *next;
};

/*
 * Decoded fields from one worker ACP_OP_JOB_RESULT frame.  Allocated briefly
 * while applying a finished job and wiped immediately afterwards.
 */
struct ac_job_outcome {
	uint32_t result;
	char access[16385];
	size_t access_length;
	uint32_t valid;
	char refresh[8193];
	int has_refresh;
	char user[ACP_USER_MAX + 1U];
	int has_user;
	char claims[4097];
	int has_claims;
	char detail[129];
	uint32_t retry_after;
	int forget;
	char scopes[ACP_SCOPES_MAX + 1U];
	uint32_t uses;
	int has_uses;
	char subject[ACP_SUBJECT_MAX + 1U];
	char address[ACP_ADDRESS_MAX + 1U];
	char name[ACP_NAME_MAX + 1U];
	char admin_url[ACP_ADMIN_URL_MAX + 1U];
};

/*
 * Per-store job table owning all running and queued refresh jobs.
 *
 * launching is 1 while an outer launch_queued pass is active; any nested
 * launch_queued call sets launch_again and returns so the outer pass rescans
 * from head without holding pointers across job_launch.
 */
struct ac_jobs {
	struct ac_refresh_job *head;
	struct ac_refresh_job *tail;
	struct ac_refresh_job *polled[AC_JOBS_MAX];
	size_t polled_count;
	uint32_t next_serial;
	int channel_busy;
	int launching;
	int launch_again;
};

static struct ac_jobs *jobs_ensure(struct ac_store *store);
static struct ac_refresh_job *job_find(struct ac_jobs *jobs, uid_t uid, const char *account_id);
static struct ac_refresh_job *job_find_sign_in(struct ac_jobs *jobs, uid_t uid);
static unsigned count_running_total(const struct ac_jobs *jobs);
static unsigned count_running_uid(const struct ac_jobs *jobs, uid_t uid);
static unsigned count_queued(const struct ac_jobs *jobs);
static int job_add_waiter(struct ac_refresh_job *job, struct ac_connection *connection, uint32_t request, const char *id, uint32_t use, uint64_t rejected);
static void job_unlink(struct ac_jobs *jobs, struct ac_refresh_job *job);
static void job_close_io(struct ac_refresh_job *job);
static void job_free_waiters(struct ac_waiter *waiters);
static void job_free(struct ac_refresh_job *job);
static void answer_waiters_end(struct ac_waiter *waiters, uint32_t result, const char *detail, uint32_t retry_after);
static void answer_waiters_end_id(struct ac_waiter *waiters, uint32_t result, const char *id);
static void answer_waiters_secret(struct ac_waiter *waiters, const char *secret, size_t length, uint64_t serial, uint32_t valid);
static void retry_waiters(struct ac_store *store, struct ac_waiter *waiters);
static int build_job_frame(uint32_t serial, const struct ac_account *account, unsigned char **out_buf, size_t *out_length);
static int build_password_job_frame(uint32_t serial, const char *address, const char *password, unsigned char **out_buf, size_t *out_length);
static int job_flush_out(struct ac_refresh_job *job);
static void job_launch(struct ac_store *store, struct ac_refresh_job *job);
static void launch_queued(struct ac_store *store);
static int parse_outcome(enum ac_job_kind kind, const void *body, size_t length, struct ac_job_outcome *outcome);
static void finish_job_offline(struct ac_store *store, struct ac_refresh_job *job, int set_hold);
static void finish_job_outcome(struct ac_store *store, struct ac_refresh_job *job, const struct ac_job_outcome *outcome);
static void finish_apple_check_outcome(struct ac_store *store, struct ac_refresh_job *job, const struct ac_job_outcome *outcome);
static void finish_apple_sign_in_outcome(struct ac_store *store, struct ac_refresh_job *job, const struct ac_job_outcome *outcome);
static void finish_page_sign_in_outcome(struct ac_store *store, struct ac_refresh_job *job, const struct ac_job_outcome *outcome);
static int kind_is_sign_in(enum ac_job_kind kind);
static struct ac_refresh_job *sign_in_begin(struct ac_store *store, struct ac_connection *connection, uint32_t request);
static void sign_in_enqueue(struct ac_store *store, struct ac_connection *connection, uint32_t request, struct ac_refresh_job *job, const char *target_id, uint32_t uses);
static void job_end_waiters(struct ac_store *store, struct ac_refresh_job *job, uint32_t result);
static void answer_waiters_admin(struct ac_waiter *waiters, const char *detail, const char *admin_url);
static int build_page_job_frame(const struct ac_refresh_job *job, const struct ac_account *account, unsigned char **out_buf, size_t *out_length);
static int job_open_page(struct ac_refresh_job *job, const struct acp_header *header);
static void job_read_in(struct ac_store *store, struct ac_refresh_job *job);

/*
 * Starts a refresh job for one account or attaches the client's request to an
 * existing refresh job for that account.
 */
void
ac_refresh_request(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	struct ac_live *live,
	size_t index,
	uint32_t use,
	uint64_t rejected,
	int for_rejected)
{
	struct ac_jobs *jobs;
	struct ac_refresh_job *job;
	const struct ac_account *account;
	unsigned running_total;
	unsigned running_uid;
	unsigned queued;
	int error;

	/* Rejects a client that already has the maximum pending requests. */
	error = ac_connection_wait(connection, request);
	if (error != 0) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Initializes the store's job tracker on first use. */
	jobs = jobs_ensure(store);
	if (jobs == NULL) {
		(void)ac_connection_done(connection, request);
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Coalesces onto an existing running or queued refresh for the same account. */
	account = &live->user.accounts[index];
	job = job_find(jobs, live->user.uid, account->id);
	if (job != NULL) {
		if (for_rejected != 0)
			job->for_rejected = 1;
		error = job_add_waiter(job, connection, request, account->id, use, rejected);
		if (error != 0) {
			(void)ac_connection_done(connection, request);
			op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		}
		return;
	}

	/* Enforces the global 64-entry job waiting queue cap when no worker slot is free now. */
	running_total = count_running_total(jobs);
	running_uid = count_running_uid(jobs, live->user.uid);
	if (running_total >= AC_JOBS_MAX || running_uid >= AC_JOBS_USER_MAX) {
		queued = count_queued(jobs);
		if (queued >= AC_JOBS_QUEUE_MAX) {
			(void)ac_connection_done(connection, request);
			op_send_end(connection, request, KL_ONLINE_SERVER, NULL, 60U);
			return;
		}
	}

	/* Allocates and appends the new refresh job. */
	job = calloc(1U, sizeof(*job));
	if (job == NULL) {
		(void)ac_connection_done(connection, request);
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	jobs->next_serial++;
	if (jobs->next_serial == 0U)
		jobs->next_serial++;
	job->kind = AC_JOB_KIND_REFRESH;
	job->state = AC_JOB_QUEUED;
	job->serial = jobs->next_serial;
	job->uid = live->user.uid;
	memcpy(job->account_id, account->id, sizeof(job->account_id));
	job->live_generation = live->generation;
	job->account_version = account->version;
	job->for_rejected = for_rejected;
	job->descriptor = -1;

	error = job_add_waiter(job, connection, request, account->id, use, rejected);
	if (error != 0) {
		free(job);
		(void)ac_connection_done(connection, request);
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	if (jobs->tail == NULL)
		jobs->head = job;
	else
		jobs->tail->next = job;
	jobs->tail = job;

	/* Launches immediately when a worker slot is available. */
	launch_queued(store);
}

/*
 * Starts an Apple IMAP password re-verification job for a rejected serial, or
 * attaches the client's request to an existing check job for that account.
 */
void
ac_apple_check_request(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	struct ac_live *live,
	size_t index,
	uint32_t use,
	uint64_t rejected)
{
	struct ac_jobs *jobs;
	struct ac_refresh_job *job;
	const struct ac_account *account;
	unsigned running_total;
	unsigned running_uid;
	unsigned queued;
	int error;

	/* Rejects a client that already has the maximum pending requests. */
	error = ac_connection_wait(connection, request);
	if (error != 0) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Initializes the store's job tracker on first use. */
	jobs = jobs_ensure(store);
	if (jobs == NULL) {
		(void)ac_connection_done(connection, request);
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Coalesces onto an existing running or queued check for the same account. */
	account = &live->user.accounts[index];
	job = job_find(jobs, live->user.uid, account->id);
	if (job != NULL) {
		error = job_add_waiter(job, connection, request, account->id, use, rejected);
		if (error != 0) {
			(void)ac_connection_done(connection, request);
			op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		}
		return;
	}

	/* Enforces the global 64-entry job waiting queue cap when no worker slot is free now. */
	running_total = count_running_total(jobs);
	running_uid = count_running_uid(jobs, live->user.uid);
	if (running_total >= AC_JOBS_MAX || running_uid >= AC_JOBS_USER_MAX) {
		queued = count_queued(jobs);
		if (queued >= AC_JOBS_QUEUE_MAX) {
			(void)ac_connection_done(connection, request);
			op_send_end(connection, request, KL_ONLINE_SERVER, NULL, 60U);
			return;
		}
	}

	/* Allocates and appends the new Apple password check job. */
	job = calloc(1U, sizeof(*job));
	if (job == NULL) {
		(void)ac_connection_done(connection, request);
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	jobs->next_serial++;
	if (jobs->next_serial == 0U)
		jobs->next_serial++;
	job->kind = AC_JOB_KIND_APPLE_CHECK;
	job->state = AC_JOB_QUEUED;
	job->serial = jobs->next_serial;
	job->uid = live->user.uid;
	memcpy(job->account_id, account->id, sizeof(job->account_id));
	job->live_generation = live->generation;
	job->account_version = account->version;
	job->for_rejected = 1;
	job->descriptor = -1;

	error = job_add_waiter(job, connection, request, account->id, use, rejected);
	if (error != 0) {
		free(job);
		(void)ac_connection_done(connection, request);
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	if (jobs->tail == NULL)
		jobs->head = job;
	else
		jobs->tail->next = job;
	jobs->tail = job;

	/* Launches immediately when a worker slot is available. */
	launch_queued(store);
}

/*
 * Starts an Apple password sign-in job, cancelling any earlier in-flight
 * sign-in belonging to the same user.
 */
void
ac_apple_sign_in_request(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const char *target_id,
	uint32_t uses,
	const char *address,
	const char *subject,
	const char *password)
{
	struct ac_refresh_job *job;
	size_t pass_length;

	/* Takes the user's one sign-in slot. */
	job = sign_in_begin(store, connection, request);
	if (job == NULL)
		return;

	/* Copies the validated credentials. */
	pass_length = strlen(password);
	job->password = malloc(pass_length + 1U);
	if (job->password == NULL) {
		job_free(job);
		(void)ac_connection_done(connection, request);
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	memcpy(job->password, password, pass_length + 1U);
	job->password_length = pass_length;
	job->kind = AC_JOB_KIND_APPLE_SIGN_IN;
	memcpy(job->address, address, strlen(address) + 1U);
	memcpy(job->subject, subject, strlen(subject) + 1U);

	/* Queues the job. */
	sign_in_enqueue(store, connection, request, job, target_id, uses);
}

/*
 * Starts a sign-in to a service on its page, cancelling any earlier in-flight
 * sign-in belonging to the same user.  target_id names the account signed in
 * again, or is NULL; page is what the browser shows at the end.
 */
void
ac_page_sign_in_request(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const char *target_id,
	unsigned service,
	uint32_t uses,
	const char *page)
{
	struct ac_refresh_job *job;

	/* Takes the user's one sign-in slot. */
	job = sign_in_begin(store, connection, request);
	if (job == NULL)
		return;

	/* The service and the words of the browser's last page. */
	job->kind = AC_JOB_KIND_PAGE_SIGN_IN;
	job->service = service;
	memcpy(job->page, page, strlen(page) + 1U);

	/* Queues the job. */
	sign_in_enqueue(store, connection, request, job, target_id, uses);
}

/*
 * Closes every running or queued job targeting an account being removed and
 * answers all waiting client requests immediately with KL_ONLINE_GONE.
 */
void
ac_refresh_remove_account(
	struct ac_store *store,
	uid_t uid,
	const char *account_id)
{
	struct ac_jobs *jobs;
	struct ac_refresh_job *job;
	struct ac_refresh_job *next;
	struct ac_waiter *waiters;
	int match;
	int differs;
	int closed_any;

	/* Nothing to cancel when no jobs exist. */
	jobs = store->jobs;
	if (jobs == NULL)
		return;

	/* Closes every matching refresh, Apple check, or re-sign-in job for this account. */
	closed_any = 0;
	job = jobs->head;
	while (job != NULL) {
		next = job->next;
		match = 0;
		if (job->uid == uid) {
			if (job->kind == AC_JOB_KIND_REFRESH || job->kind == AC_JOB_KIND_APPLE_CHECK) {
				differs = strcmp(job->account_id, account_id);
				if (differs == 0)
					match = 1;
			} else if (job->has_target_id != 0) {
				differs = strcmp(job->account_id, account_id);
				if (differs == 0)
					match = 1;
			}
		}
		if (match != 0) {
			waiters = job->waiters;
			job->waiters = NULL;
			job->waiters_tail = NULL;
			job_unlink(jobs, job);
			job_free(job);
			answer_waiters_end(waiters, KL_ONLINE_GONE, NULL, 0U);
			closed_any = 1;
		}
		job = next;
	}

	/* Launches queued jobs into any worker slots just freed. */
	if (closed_any != 0)
		launch_queued(store);
}

/*
 * Removes one cancelled request from any job it was waiting on; a cancelled
 * sign-in job closes its worker socket immediately.
 */
void
ac_refresh_cancel_request(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request)
{
	struct ac_refresh_job *job;
	struct ac_refresh_job *next;
	struct ac_waiter **link;
	struct ac_waiter *waiter;
	struct ac_waiter *prev;
	int sign_in;

	/* Nothing to remove when no jobs exist. */
	if (store->jobs == NULL)
		return;

	/* Walks every job's waiter list and unlinks the matching request. */
	job = store->jobs->head;
	while (job != NULL) {
		next = job->next;
		prev = NULL;
		link = &job->waiters;
		while (*link != NULL) {
			waiter = *link;
			if (waiter->connection == connection && waiter->request == request) {
				*link = waiter->next;
				if (job->waiters_tail == waiter)
					job->waiters_tail = prev;
				free(waiter);
				sign_in = kind_is_sign_in(job->kind);
				if (sign_in != 0) {
					/* Closes the sign-in worker socket so no account is created after cancel. */
					job_unlink(store->jobs, job);
					job_free(job);
					launch_queued(store);
				}
				return;
			}
			prev = waiter;
			link = &waiter->next;
		}
		job = next;
	}
}

/*
 * Removes every waiter belonging to a closing connection; active sign-in jobs
 * of that connection are cancelled immediately, while refresh and check jobs
 * keep running for other clients.
 */
void
ac_refresh_drop_connection(
	struct ac_store *store,
	struct ac_connection *connection)
{
	struct ac_refresh_job *job;
	struct ac_refresh_job *next;
	struct ac_waiter **link;
	struct ac_waiter *waiter;
	struct ac_waiter *prev;
	int dropped_sign_in;
	int closed_any;
	int sign_in;

	/* Nothing to detach when no jobs exist. */
	if (store->jobs == NULL)
		return;

	/* Removes all waiters owned by connection from every job. */
	closed_any = 0;
	job = store->jobs->head;
	while (job != NULL) {
		next = job->next;
		dropped_sign_in = 0;
		prev = NULL;
		link = &job->waiters;
		while (*link != NULL) {
			waiter = *link;
			if (waiter->connection == connection) {
				*link = waiter->next;
				if (job->waiters_tail == waiter)
					job->waiters_tail = prev;
				free(waiter);
				sign_in = kind_is_sign_in(job->kind);
				if (sign_in != 0)
					dropped_sign_in = 1;
				continue;
			}
			prev = waiter;
			link = &waiter->next;
		}
		if (dropped_sign_in != 0) {
			job_unlink(store->jobs, job);
			job_free(job);
			closed_any = 1;
		}
		job = next;
	}

	/* Launches queued jobs if a cancelled sign-in freed a slot. */
	if (closed_any != 0)
		launch_queued(store);
}

/*
 * Reports whether store currently has any running or queued job for uid.
 */
int
ac_refresh_has_uid(
	const struct ac_store *store,
	uid_t uid)
{
	const struct ac_refresh_job *job;

	/* No jobs exist yet. */
	if (store->jobs == NULL)
		return 0;

	/* Scans running and queued jobs for uid. */
	for (job = store->jobs->head; job != NULL; job = job->next) {
		if (job->uid == uid)
			return 1;
	}

	/* Reports no active job for uid. */
	return 0;
}

/*
 * Populates pollfd entries for every running worker job socket and records the
 * corresponding jobs for ac_refresh_poll_handle.
 */
size_t
ac_refresh_poll_fill(
	struct ac_store *store,
	struct pollfd *watched,
	size_t max_entries)
{
	struct ac_jobs *jobs;
	struct ac_refresh_job *job;
	size_t count;

	/* Nothing to watch when no jobs exist. */
	jobs = store->jobs;
	if (jobs == NULL)
		return 0U;

	/* Registers every running job socket for POLLIN (and POLLOUT while sending its request). */
	count = 0U;
	for (job = jobs->head; job != NULL; job = job->next) {
		if (job->state != AC_JOB_RUNNING || job->descriptor < 0)
			continue;
		if (count >= max_entries || count >= AC_JOBS_MAX)
			break;
		watched[count].fd = job->descriptor;
		watched[count].events = POLLIN;
		if (job->out_buf != NULL && job->out_sent < job->out_length)
			watched[count].events |= POLLOUT;
		watched[count].revents = 0;
		jobs->polled[count] = job;
		count++;
	}
	jobs->polled_count = count;

	/* Succeeded: count of job descriptors added. */
	return count;
}

/*
 * Handles ready worker job sockets reported by poll and launches queued jobs
 * once worker slots become available.
 */
void
ac_refresh_poll_handle(
	struct ac_store *store,
	const struct pollfd *watched,
	size_t count)
{
	struct ac_jobs *jobs;
	struct ac_refresh_job *job;
	size_t i;
	int error;

	/* Nothing to handle when no jobs exist. */
	jobs = store->jobs;
	if (jobs == NULL)
		return;

	/* Processes each polled job socket; job_read_in may unlink and free job. */
	if (count > jobs->polled_count)
		count = jobs->polled_count;
	for (i = 0U; i < count; i++) {
		job = jobs->polled[i];
		jobs->polled[i] = NULL;
		if (job == NULL || watched[i].revents == 0)
			continue;
		if ((watched[i].revents & POLLOUT) != 0 && job->out_buf != NULL) {
			error = job_flush_out(job);
			if (error != 0) {
				finish_job_offline(store, job, 1);
				continue;
			}
		}
		if ((watched[i].revents & (POLLIN | POLLHUP | POLLERR)) != 0)
			job_read_in(store, job);
	}
	jobs->polled_count = 0U;

	/* Launches queued jobs into any freed slots (or retries after channel EAGAIN). */
	launch_queued(store);
}

/*
 * Shortens poll's timeout when queued jobs are waiting to retry submission
 * after a transient EAGAIN on the store-to-net channel.
 */
int
ac_refresh_poll_timeout(
	const struct ac_store *store,
	int current_timeout)
{
	/* Keeps the caller's timeout unless the channel previously pushed back. */
	if (store->jobs == NULL || store->jobs->channel_busy == 0)
		return current_timeout;
	if (current_timeout < 0 || current_timeout > AC_RETRY_SEND_MS)
		return AC_RETRY_SEND_MS;

	/* Succeeded: caller's timeout is already short enough. */
	return current_timeout;
}

/*
 * Closes all job sockets, wipes buffers and frees store->jobs.
 */
void
ac_refresh_shutdown(
	struct ac_store *store)
{
	struct ac_refresh_job *job;
	struct ac_refresh_job *next;

	/* Nothing to release when no jobs were created. */
	if (store->jobs == NULL)
		return;

	/* Releases every running and queued job. */
	job = store->jobs->head;
	while (job != NULL) {
		next = job->next;
		job_free(job);
		job = next;
	}
	free(store->jobs);
	store->jobs = NULL;
}

/* Allocates store->jobs lazily on first use. */
static struct ac_jobs *
jobs_ensure(
	struct ac_store *store)
{
	/* Reuses existing tracker when already allocated. */
	if (store->jobs != NULL)
		return store->jobs;

	/* Allocates zero-initialized job tracker. */
	store->jobs = calloc(1U, sizeof(*store->jobs));
	return store->jobs;
}

/* Finds a running or queued refresh or Apple check job for (uid, account_id), or NULL. */
static struct ac_refresh_job *
job_find(
	struct ac_jobs *jobs,
	uid_t uid,
	const char *account_id)
{
	struct ac_refresh_job *job;
	int differs;

	/* Scans the list for a token-servicing job on the same user and account. */
	for (job = jobs->head; job != NULL; job = job->next) {
		if (job->uid != uid)
			continue;
		if (job->kind != AC_JOB_KIND_REFRESH && job->kind != AC_JOB_KIND_APPLE_CHECK)
			continue;
		differs = strcmp(job->account_id, account_id);
		if (differs == 0)
			return job;
	}

	/* Reports none found. */
	return NULL;
}

/* Finds a running or queued sign-in job belonging to uid, or NULL. */
static struct ac_refresh_job *
job_find_sign_in(
	struct ac_jobs *jobs,
	uid_t uid)
{
	struct ac_refresh_job *job;
	int sign_in;

	/* Scans for an active sign-in job of uid. */
	for (job = jobs->head; job != NULL; job = job->next) {
		sign_in = kind_is_sign_in(job->kind);
		if (job->uid == uid && sign_in != 0)
			return job;
	}

	/* Reports none found. */
	return NULL;
}

/* Counts currently running jobs across all users. */
static unsigned
count_running_total(
	const struct ac_jobs *jobs)
{
	const struct ac_refresh_job *job;
	unsigned count;

	/* Tallies AC_JOB_RUNNING entries. */
	count = 0U;
	for (job = jobs->head; job != NULL; job = job->next) {
		if (job->state == AC_JOB_RUNNING)
			count++;
	}

	/* Succeeded: running count. */
	return count;
}

/* Counts currently running jobs belonging to uid. */
static unsigned
count_running_uid(
	const struct ac_jobs *jobs,
	uid_t uid)
{
	const struct ac_refresh_job *job;
	unsigned count;

	/* Tallies AC_JOB_RUNNING entries for uid. */
	count = 0U;
	for (job = jobs->head; job != NULL; job = job->next) {
		if (job->state == AC_JOB_RUNNING && job->uid == uid)
			count++;
	}

	/* Succeeded: per-user running count. */
	return count;
}

/* Counts jobs currently queued waiting for a worker slot. */
static unsigned
count_queued(
	const struct ac_jobs *jobs)
{
	const struct ac_refresh_job *job;
	unsigned count;

	/* Tallies AC_JOB_QUEUED entries. */
	count = 0U;
	for (job = jobs->head; job != NULL; job = job->next) {
		if (job->state == AC_JOB_QUEUED)
			count++;
	}

	/* Succeeded: queued count. */
	return count;
}

/* Appends one client request waiter to job; 0 or ENOMEM. */
static int
job_add_waiter(
	struct ac_refresh_job *job,
	struct ac_connection *connection,
	uint32_t request,
	const char *id,
	uint32_t use,
	uint64_t rejected)
{
	struct ac_waiter *waiter;

	/* Allocates and populates the waiter node. */
	waiter = calloc(1U, sizeof(*waiter));
	if (waiter == NULL)
		return ENOMEM;
	waiter->connection = connection;
	waiter->request = request;
	memcpy(waiter->id, id, sizeof(waiter->id));
	waiter->use = use;
	waiter->rejected = rejected;
	if (job->waiters_tail == NULL)
		job->waiters = waiter;
	else
		job->waiters_tail->next = waiter;
	job->waiters_tail = waiter;

	/* Succeeded: waiter attached. */
	return 0;
}

/* Removes job from jobs->head..tail and clears any polled slot referencing it. */
static void
job_unlink(
	struct ac_jobs *jobs,
	struct ac_refresh_job *job)
{
	struct ac_refresh_job **link;
	struct ac_refresh_job *prev;
	size_t i;

	/* Clears any active poll reference so an unlinked job is never touched again. */
	for (i = 0U; i < jobs->polled_count; i++) {
		if (jobs->polled[i] == job)
			jobs->polled[i] = NULL;
	}

	/* Walks the singly-linked list and updates head/tail pointers. */
	prev = NULL;
	for (link = &jobs->head; *link != NULL; link = &(*link)->next) {
		if (*link == job) {
			*link = job->next;
			if (jobs->tail == job)
				jobs->tail = prev;
			job->next = NULL;
			return;
		}
		prev = *link;
	}
}

/* Closes a job's socket and wipes and frees its I/O buffers. */
static void
job_close_io(
	struct ac_refresh_job *job)
{
	/* Closes the worker socket when open. */
	if (job->descriptor >= 0) {
		(void)close(job->descriptor);
		job->descriptor = -1;
	}

	/* Wipes and frees the outgoing job buffer if not already released. */
	if (job->out_buf != NULL) {
		pk_crypto_wipe(job->out_buf, ACP_FRAME_MAX);
		free(job->out_buf);
		job->out_buf = NULL;
		job->out_length = 0U;
		job->out_sent = 0U;
	}

	/* Wipes and frees the incoming result buffer when allocated. */
	if (job->in_buf != NULL) {
		pk_crypto_wipe(job->in_buf, ACP_FRAME_MAX);
		free(job->in_buf);
		job->in_buf = NULL;
		job->in_have = 0U;
	}
}

/* Frees a linked list of waiters. */
static void
job_free_waiters(
	struct ac_waiter *waiters)
{
	struct ac_waiter *next;

	/* Releases every node. */
	while (waiters != NULL) {
		next = waiters->next;
		free(waiters);
		waiters = next;
	}
}

/* Closes I/O, wipes credentials, frees waiters and frees job itself. */
static void
job_free(
	struct ac_refresh_job *job)
{
	/* Wipes any queued sign-in password and metadata. */
	if (job->password != NULL) {
		pk_crypto_wipe(job->password, job->password_length + 1U);
		free(job->password);
		job->password = NULL;
		job->password_length = 0U;
	}
	pk_crypto_wipe(job->address, sizeof(job->address));
	pk_crypto_wipe(job->subject, sizeof(job->subject));

	/* Releases socket, buffers, waiters and struct. */
	job_close_io(job);
	job_free_waiters(job->waiters);
	free(job);
}

/* Sends an ACP_OP_END answer to every waiting client request and frees the waiter list. */
static void
answer_waiters_end(
	struct ac_waiter *waiters,
	uint32_t result,
	const char *detail,
	uint32_t retry_after)
{
	struct ac_waiter *waiter;
	struct ac_waiter *next;

	/* Answers each connected waiter and releases its waiting slot. */
	waiter = waiters;
	while (waiter != NULL) {
		next = waiter->next;
		if (waiter->connection->descriptor >= 0 && !waiter->connection->broken) {
			(void)ac_connection_done(waiter->connection, waiter->request);
			op_send_end(waiter->connection, waiter->request, result, detail, retry_after);
		}
		free(waiter);
		waiter = next;
	}
}

/* Sends an ACP_OP_END answer with an account id to every waiting client request and frees the list. */
static void
answer_waiters_end_id(
	struct ac_waiter *waiters,
	uint32_t result,
	const char *id)
{
	struct ac_waiter *waiter;
	struct ac_waiter *next;

	/* Answers each connected waiter with the saved account id. */
	waiter = waiters;
	while (waiter != NULL) {
		next = waiter->next;
		if (waiter->connection->descriptor >= 0 && !waiter->connection->broken) {
			(void)ac_connection_done(waiter->connection, waiter->request);
			op_send_end_id(waiter->connection, waiter->request, result, id);
		}
		free(waiter);
		waiter = next;
	}
}

/* Sends an ACP_OP_SECRET answer to every waiting client request and frees the waiter list. */
static void
answer_waiters_secret(
	struct ac_waiter *waiters,
	const char *secret,
	size_t length,
	uint64_t serial,
	uint32_t valid)
{
	struct ac_waiter *waiter;
	struct ac_waiter *next;

	/* Answers each connected waiter with the refreshed access token. */
	waiter = waiters;
	while (waiter != NULL) {
		next = waiter->next;
		if (waiter->connection->descriptor >= 0 && !waiter->connection->broken) {
			(void)ac_connection_done(waiter->connection, waiter->request);
			op_send_secret(waiter->connection, waiter->request, secret, length, NULL, serial, valid);
		}
		free(waiter);
		waiter = next;
	}
}

/* Re-runs every waiting request from the beginning after a stale refresh result was discarded. */
static void
retry_waiters(
	struct ac_store *store,
	struct ac_waiter *waiters)
{
	struct ac_waiter *waiter;
	struct ac_waiter *next;

	/* Releases each request's waiting slot and re-evaluates it against the current state. */
	waiter = waiters;
	while (waiter != NULL) {
		next = waiter->next;
		if (waiter->connection->descriptor >= 0 && !waiter->connection->broken) {
			(void)ac_connection_done(waiter->connection, waiter->request);
			op_token_serve(store, waiter->connection, waiter->request, waiter->id, waiter->use, waiter->rejected);
		}
		free(waiter);
		waiter = next;
	}
}

/* Encodes an ACP_OP_JOB_REFRESH frame for account into an allocated buffer. */
static int
build_job_frame(
	uint32_t serial,
	const struct ac_account *account,
	unsigned char **out_buf,
	size_t *out_length)
{
	struct acp_writer writer;
	unsigned char *buffer;
	size_t length;

	/* Allocates one protocol frame buffer for the outgoing refresh job. */
	buffer = malloc(ACP_FRAME_MAX);
	if (buffer == NULL)
		return ENOMEM;

	/* Encodes SERVICE, REFRESH and SCOPES as required by the job protocol. */
	acp_begin(&writer, buffer, ACP_FRAME_MAX, ACP_OP_JOB_REFRESH, serial);
	acp_put_u32(&writer, ACP_TAG_SERVICE, account->service);
	acp_put_text(&writer, ACP_TAG_REFRESH, account->secret);
	acp_put_text(&writer, ACP_TAG_SCOPES, account->scopes);
	length = acp_end(&writer);
	if (length == 0U) {
		pk_crypto_wipe(buffer, ACP_FRAME_MAX);
		free(buffer);
		return ENOSPC;
	}

	/* Succeeded: outgoing job frame ready. */
	*out_buf = buffer;
	*out_length = length;
	return 0;
}

/* Encodes an ACP_OP_JOB_PASSWORD frame into an allocated buffer. */
static int
build_password_job_frame(
	uint32_t serial,
	const char *address,
	const char *password,
	unsigned char **out_buf,
	size_t *out_length)
{
	struct acp_writer writer;
	unsigned char *buffer;
	size_t length;

	/* Allocates one protocol frame buffer for the outgoing password check job. */
	buffer = malloc(ACP_FRAME_MAX);
	if (buffer == NULL)
		return ENOMEM;

	/* Encodes ADDRESS and SECRET as required by the job protocol. */
	acp_begin(&writer, buffer, ACP_FRAME_MAX, ACP_OP_JOB_PASSWORD, serial);
	acp_put_text(&writer, ACP_TAG_ADDRESS, address);
	acp_put_bytes(&writer, ACP_TAG_SECRET, password, strlen(password));
	length = acp_end(&writer);
	if (length == 0U) {
		pk_crypto_wipe(buffer, ACP_FRAME_MAX);
		free(buffer);
		return ENOSPC;
	}

	/* Succeeded: outgoing job frame ready. */
	*out_buf = buffer;
	*out_length = length;
	return 0;
}

/* Writes remaining bytes of job->out_buf non-blockingly, wiping it once sent; 0 or errno. */
static int
job_flush_out(
	struct ac_refresh_job *job)
{
	ssize_t sent;

	/* Nothing left to send. */
	if (job->out_buf == NULL)
		return 0;

	/* Sends as much as the non-blocking job socket accepts right now. */
	while (job->out_sent < job->out_length) {
		sent = send(job->descriptor, job->out_buf + job->out_sent, job->out_length - job->out_sent, MSG_DONTWAIT | MSG_NOSIGNAL);
		if (sent < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				return 0;
			return errno;
		}
		job->out_sent += (size_t)sent;
	}

	/* Wipes and frees the refresh-token-bearing outgoing frame immediately once written. */
	pk_crypto_wipe(job->out_buf, ACP_FRAME_MAX);
	free(job->out_buf);
	job->out_buf = NULL;
	job->out_length = 0U;
	job->out_sent = 0U;

	/* Succeeded: full job request handed to the worker socket. */
	return 0;
}

/* Starts one queued worker job by sending a new worker socket over store->channel. */
static void
job_launch(
	struct ac_store *store,
	struct ac_refresh_job *job)
{
	struct ac_live *live;
	const struct ac_account *account;
	struct ac_waiter *waiters;
	uint32_t limit;
	int pair[2];
	int status;
	int error;

	/* Loads current user state before building the worker request. */
	error = ac_live_get(store, job->uid, &live);
	if (error != 0) {
		waiters = job->waiters;
		job->waiters = NULL;
		job->waiters_tail = NULL;
		job_unlink(store->jobs, job);
		job_free(job);
		answer_waiters_end(waiters, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Builds the outgoing job frame according to the job kind. */
	limit = AC_REFRESH_TIMEOUT_SEC;
	if (job->kind == AC_JOB_KIND_PAGE_SIGN_IN) {
		/* The account signed in again may have gone or changed while the job waited. */
		account = NULL;
		if (job->has_target_id != 0) {
			account = ac_account_find(&live->user, job->account_id);
			if (account == NULL) {
				job_end_waiters(store, job, KL_ONLINE_GONE);
				return;
			}
			if (account->service != job->service) {
				job_end_waiters(store, job, KL_ONLINE_FAILED);
				return;
			}
		}
		limit = AC_SIGN_IN_TIMEOUT_SEC;
		error = build_page_job_frame(job, account, &job->out_buf, &job->out_length);
	} else if (job->kind == AC_JOB_KIND_APPLE_SIGN_IN) {
		if (job->has_target_id != 0) {
			account = ac_account_find(&live->user, job->account_id);
			if (account == NULL || account->service != KL_ONLINE_SERVICE_APPLE) {
				waiters = job->waiters;
				job->waiters = NULL;
				job->waiters_tail = NULL;
				job_unlink(store->jobs, job);
				job_free(job);
				answer_waiters_end(waiters, account == NULL ? KL_ONLINE_GONE : KL_ONLINE_FAILED, NULL, 0U);
				return;
			}
		} else {
			account = ac_account_match(&live->user, KL_ONLINE_SERVICE_APPLE, job->subject);
			if (account == NULL && live->user.account_count >= AC_ACCOUNTS_MAX) {
				waiters = job->waiters;
				job->waiters = NULL;
				job->waiters_tail = NULL;
				job_unlink(store->jobs, job);
				job_free(job);
				answer_waiters_end(waiters, KL_ONLINE_FULL, NULL, 0U);
				return;
			}
		}
		error = build_password_job_frame(job->serial, job->address, job->password, &job->out_buf, &job->out_length);
	} else {
		/* Re-verifies that the user's file and account version still match before spawning a worker. */
		account = ac_account_find(&live->user, job->account_id);
		if (live->generation != job->live_generation ||
		    account == NULL ||
		    account->version != job->account_version ||
		    account->state != KL_ONLINE_OK ||
		    account->secret[0] == '\0') {
			waiters = job->waiters;
			job->waiters = NULL;
			job->waiters_tail = NULL;
			job_unlink(store->jobs, job);
			job_free(job);
			retry_waiters(store, waiters);
			return;
		}
		if (job->kind == AC_JOB_KIND_APPLE_CHECK)
			error = build_password_job_frame(job->serial, account->address, account->secret, &job->out_buf, &job->out_length);
		else
			error = build_job_frame(job->serial, account, &job->out_buf, &job->out_length);
	}
	if (error != 0) {
		finish_job_offline(store, job, 0);
		return;
	}
	job->in_buf = malloc(ACP_FRAME_MAX);
	if (job->in_buf == NULL) {
		finish_job_offline(store, job, 0);
		return;
	}

	/* Opens the stream socketpair between the store and the worker. */
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	if (status != 0) {
		finish_job_offline(store, job, 0);
		return;
	}
	(void)fcntl(pair[0], F_SETFL, O_NONBLOCK);
	(void)fcntl(pair[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(pair[1], F_SETFD, FD_CLOEXEC);

	/* Passes the worker's end over the store-to-net channel with the job's time limit. */
	error = ac_job_send(store->channel, job->serial, limit, pair[1]);
	(void)close(pair[1]);
	if (error == EAGAIN || error == EWOULDBLOCK) {
		/* Leaves the job queued and wipes its temporary buffers until the channel drains. */
		(void)close(pair[0]);
		job_close_io(job);
		store->jobs->channel_busy = 1;
		return;
	}
	if (error != 0) {
		(void)close(pair[0]);
		finish_job_offline(store, job, 0);
		return;
	}

	/* Wipes the queued sign-in password copy now that the worker frame owns it. */
	if (job->password != NULL) {
		pk_crypto_wipe(job->password, job->password_length + 1U);
		free(job->password);
		job->password = NULL;
		job->password_length = 0U;
	}

	/* Marks the job running and writes the job frame right away. */
	store->jobs->channel_busy = 0;
	job->descriptor = pair[0];
	job->state = AC_JOB_RUNNING;
	error = job_flush_out(job);
	if (error != 0)
		finish_job_offline(store, job, 1);
}

/* Launches queued jobs in FIFO order while global (8) and per-user (4) limits allow. */
static void
launch_queued(
	struct ac_store *store)
{
	struct ac_jobs *jobs;
	struct ac_refresh_job *job;
	unsigned running_total;
	unsigned running_uid;
	int launched;

	/* Nothing to start when no jobs exist. */
	jobs = store->jobs;
	if (jobs == NULL)
		return;

	/* Defers nested launches to the active pass so no job pointer is kept across job_launch. */
	if (jobs->launching != 0) {
		jobs->launch_again = 1;
		return;
	}

	/*
	 * Marks a launch pass in progress so re-entrant calls from retry_waiters
	 * only request another scan, and clears any earlier channel backpressure.
	 */
	jobs->launching = 1;
	jobs->channel_busy = 0;

	/* Scans from the head after every launch attempt until nothing eligible remains. */
	for (;;) {
		/* Clears any pending re-scan mark before inspecting the queue from its head. */
		jobs->launch_again = 0;
		launched = 0;

		/* Stops immediately once all global worker slots are occupied. */
		running_total = count_running_total(jobs);
		if (running_total >= AC_JOBS_MAX)
			break;

		/* Picks the first queued job whose user has a free worker slot. */
		for (job = jobs->head; job != NULL; job = job->next) {
			/* Running jobs already hold a worker slot. */
			if (job->state != AC_JOB_QUEUED)
				continue;

			/* Launches the earliest eligible queued job and restarts from head afterwards. */
			running_uid = count_running_uid(jobs, job->uid);
			if (running_uid < AC_JOBS_USER_MAX) {
				job_launch(store, job);
				launched = 1;
				break;
			}
		}

		/* Yields to the poll loop while the worker channel refuses new descriptors. */
		if (jobs->channel_busy != 0)
			break;

		/* Finishes when a complete scan found no eligible job and no nested call asked to rescan. */
		if (launched == 0 && jobs->launch_again == 0)
			break;
	}

	/* Clears the active launch marks before returning to the caller. */
	jobs->launch_again = 0;
	jobs->launching = 0;
}

/* Decodes a checked ACP_OP_JOB_RESULT body into outcome; 0 or EPROTO. */
static int
parse_outcome(
	enum ac_job_kind kind,
	const void *body,
	size_t length,
	struct ac_job_outcome *outcome)
{
	struct acp_reader reader;
	struct acp_item item;
	const void *nul_byte;
	uint32_t value;
	int status;
	int error;

	/* Clears the output before scanning TLV items. */
	memset(outcome, 0, sizeof(*outcome));
	acp_read(&reader, body, length);
	for (;;) {
		status = acp_next(&reader, &item);
		if (status < 0)
			return EPROTO;
		if (status == 0)
			break;

		/* Extracts each tag relevant to refresh, password and sign-in results. */
		switch (item.tag) {
		case ACP_TAG_RESULT:
			error = acp_u32(&item, &outcome->result);
			if (error != 0)
				return error;
			break;
		case ACP_TAG_SECRET:
			if (item.length == 0U || item.length >= sizeof(outcome->access))
				return EPROTO;
			memcpy(outcome->access, item.data, item.length);
			outcome->access[item.length] = '\0';
			outcome->access_length = item.length;
			break;
		case ACP_TAG_VALID:
			error = acp_u32(&item, &outcome->valid);
			if (error != 0)
				return error;
			break;
		case ACP_TAG_REFRESH:
			error = acp_text(&item, outcome->refresh, sizeof(outcome->refresh));
			if (error != 0)
				return error;
			if (outcome->refresh[0] != '\0')
				outcome->has_refresh = 1;
			break;
		case ACP_TAG_USER:
			error = acp_text(&item, outcome->user, sizeof(outcome->user));
			if (error != 0)
				return error;
			if (outcome->user[0] != '\0')
				outcome->has_user = 1;
			break;
		case ACP_TAG_CLAIMS:
			error = acp_text(&item, outcome->claims, sizeof(outcome->claims));
			if (error != 0)
				return error;
			if (outcome->claims[0] != '\0')
				outcome->has_claims = 1;
			break;
		case ACP_TAG_DETAIL:
			error = acp_text(&item, outcome->detail, sizeof(outcome->detail));
			if (error != 0)
				return error;
			break;
		case ACP_TAG_RETRY_AFTER:
			error = acp_u32(&item, &outcome->retry_after);
			if (error != 0)
				return error;
			break;
		case ACP_TAG_FORGET:
			error = acp_u32(&item, &value);
			if (error != 0)
				return error;
			outcome->forget = value != 0U ? 1 : 0;
			break;
		case ACP_TAG_SCOPES:
			error = acp_text(&item, outcome->scopes, sizeof(outcome->scopes));
			if (error != 0)
				return error;
			break;
		case ACP_TAG_USES:
			error = acp_u32(&item, &outcome->uses);
			if (error != 0)
				return error;
			outcome->has_uses = 1;
			break;
		case ACP_TAG_SUBJECT:
			error = acp_text(&item, outcome->subject, sizeof(outcome->subject));
			if (error != 0)
				return error;
			break;
		case ACP_TAG_ADDRESS:
			error = acp_text(&item, outcome->address, sizeof(outcome->address));
			if (error != 0)
				return error;
			break;
		case ACP_TAG_NAME:
			error = acp_text(&item, outcome->name, sizeof(outcome->name));
			if (error != 0)
				return error;
			break;
		case ACP_TAG_ADMIN_URL:
			error = acp_text(&item, outcome->admin_url, sizeof(outcome->admin_url));
			if (error != 0)
				return error;
			break;
		default:
			break;
		}
	}

	/* Enforces required fields for a successful result according to job kind. */
	if (outcome->result == KL_ONLINE_OK) {
		if (kind == AC_JOB_KIND_REFRESH) {
			if (outcome->access_length == 0U || outcome->valid == 0U)
				return EPROTO;
		} else if (kind == AC_JOB_KIND_PAGE_SIGN_IN) {
			if (outcome->access_length == 0U || outcome->valid == 0U || outcome->has_refresh == 0 ||
			    outcome->has_uses == 0 || outcome->scopes[0] == '\0' || outcome->subject[0] == '\0' ||
			    outcome->address[0] == '\0' || outcome->name[0] == '\0')
				return EPROTO;
			nul_byte = memchr(outcome->access, '\0', outcome->access_length);
			if (nul_byte != NULL)
				return EPROTO;
		} else {
			if (outcome->access_length == 0U ||
			    outcome->access_length > ACP_NAMED_SECRET_MAX ||
			    outcome->has_user == 0)
				return EPROTO;
			nul_byte = memchr(outcome->access, '\0', outcome->access_length);
			if (nul_byte != NULL)
				return EPROTO;
		}
	}

	/* Succeeded: worker result decoded. */
	return 0;
}

/* Finishes a job when the worker socket closes prematurely (OFFLINE for refresh/check, FAILED for sign-in). */
static void
finish_job_offline(
	struct ac_store *store,
	struct ac_refresh_job *job,
	int set_hold)
{
	struct ac_job_outcome outcome;
	struct ac_waiter *waiters;
	int sign_in;

	/* Premature EOF on a sign-in job always finishes as FAILED without recording a hold. */
	sign_in = kind_is_sign_in(job->kind);
	if (sign_in != 0) {
		job_end_waiters(store, job, KL_ONLINE_FAILED);
		return;
	}

	/* Synthesizes an OFFLINE outcome; when set_hold is 0, skips storing the hold. */
	if (set_hold == 0) {
		waiters = job->waiters;
		job->waiters = NULL;
		job->waiters_tail = NULL;
		job_unlink(store->jobs, job);
		job_free(job);
		answer_waiters_end(waiters, KL_ONLINE_OFFLINE, NULL, 0U);
		return;
	}
	memset(&outcome, 0, sizeof(outcome));
	outcome.result = KL_ONLINE_OFFLINE;
	if (job->kind == AC_JOB_KIND_APPLE_CHECK)
		finish_apple_check_outcome(store, job, &outcome);
	else
		finish_job_outcome(store, job, &outcome);
}

/* Applies a decoded refresh job outcome to the account state and answers all waiters. */
static void
finish_job_outcome(
	struct ac_store *store,
	struct ac_refresh_job *job,
	const struct ac_job_outcome *outcome)
{
	struct ac_live *live;
	struct ac_account *account;
	struct ac_token *token;
	struct ac_hold *hold;
	struct ac_waiter *waiters;
	struct timespec now;
	time_t real_now;
	char *copied;
	uid_t uid;
	uint64_t generation;
	uint32_t version;
	uint32_t retry_after;
	size_t index;
	int for_rejected;
	int need_save;
	int changed;
	int clock_status;
	int error;

	/* Detaches job and its waiter list before mutating state or retrying waiters. */
	uid = job->uid;
	generation = job->live_generation;
	version = job->account_version;
	for_rejected = job->for_rejected;
	waiters = job->waiters;
	job->waiters = NULL;
	job->waiters_tail = NULL;
	job_unlink(store->jobs, job);

	/* Loads current user state (re-checking the file on disk via ac_vault_same). */
	error = ac_live_get(store, uid, &live);
	if (error != 0) {
		job_free(job);
		answer_waiters_end(waiters, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	account = ac_account_find(&live->user, job->account_id);

	/* Discards the result and retries waiters if the file or account version changed. */
	if (live->generation != generation || account == NULL || account->version != version) {
		job_free(job);
		retry_waiters(store, waiters);
		return;
	}
	index = (size_t)(account - live->user.accounts);
	token = &live->tokens[index];
	hold = &live->holds[index];
	job_free(job);

	/* Samples clocks for token expiry and failure hold windows. */
	clock_status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (clock_status != 0) {
		answer_waiters_end(waiters, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	real_now = time(NULL);

	/* Handles a successful refresh: save any new refresh token BEFORE answering clients. */
	if (outcome->result == KL_ONLINE_OK) {
		/* Allocates the cached access token first so OOM never leaves a half-applied state. */
		copied = malloc(outcome->access_length + 1U);
		if (copied == NULL) {
			answer_waiters_end(waiters, KL_ONLINE_FAILED, NULL, 0U);
			return;
		}
		memcpy(copied, outcome->access, outcome->access_length + 1U);

		/* Updates the account in memory and saves rotated refresh tokens BEFORE answering. */
		need_save = live->dirty[index];
		account->used = (int64_t)real_now;
		if (outcome->has_refresh != 0) {
			pk_crypto_wipe(account->secret, sizeof(account->secret));
			memcpy(account->secret, outcome->refresh, strlen(outcome->refresh) + 1U);
			need_save = 1;
		}
		if (account->claims[0] != '\0') {
			pk_crypto_wipe(account->claims, sizeof(account->claims));
			need_save = 1;
		}
		if (need_save != 0) {
			error = ac_live_save(store, live, 0);
			if (error == ESTALE) {
				/* The user's file changed right before saving: discard and retry. */
				pk_crypto_wipe(copied, outcome->access_length + 1U);
				free(copied);
				retry_waiters(store, waiters);
				return;
			}
			if (error != 0) {
				/*
				 * Keeps the new refresh token in memory, marks it dirty for the
				 * next refresh, logs only the uid, and still hands out the access
				 * token.
				 */
				syslog(LOG_ERR, "could not save refreshed token for user %lu: %s", (unsigned long)uid, strerror(error));
				live->dirty[index] = 1;
			} else {
				live->dirty[index] = 0;
			}
		}

		/* Publishes the cached access token and answers all waiters. */
		ac_token_clear(token);
		token->value = copied;
		token->length = outcome->access_length;
		token->serial = ac_store_next_serial(store);
		token->good = now;
		token->good.tv_sec += (time_t)outcome->valid;
		token->good_real = real_now + (time_t)outcome->valid;
		token->given = now;
		token->renewed = for_rejected;
		hold->result = 0U;
		hold->detail[0] = '\0';
		answer_waiters_secret(waiters, token->value, token->length, token->serial, outcome->valid);
		return;
	}

	/* Handles a failed refresh: saves claims, updates SIGN_IN / FORGET, or records a hold. */
	need_save = 0;
	changed = 0;
	retry_after = 0U;
	if (outcome->has_claims != 0) {
		pk_crypto_wipe(account->claims, sizeof(account->claims));
		memcpy(account->claims, outcome->claims, strlen(outcome->claims) + 1U);
		need_save = 1;
	}
	if (outcome->result == KL_ONLINE_SIGN_IN) {
		ac_token_clear(token);
		hold->result = 0U;
		hold->detail[0] = '\0';
		if (account->state != KL_ONLINE_SIGN_IN) {
			account->state = KL_ONLINE_SIGN_IN;
			changed = 1;
			need_save = 1;
		}
		if (outcome->forget != 0 && account->secret[0] != '\0') {
			pk_crypto_wipe(account->secret, sizeof(account->secret));
			need_save = 1;
		}
	} else if (outcome->result == KL_ONLINE_OFFLINE) {
		hold->result = KL_ONLINE_OFFLINE;
		hold->until = now;
		hold->until.tv_sec += AC_OFFLINE_HOLD;
		hold->detail[0] = '\0';
	} else if (outcome->result == KL_ONLINE_SERVER) {
		retry_after = outcome->retry_after;
		if (retry_after < ACP_RETRY_AFTER_MIN)
			retry_after = 60U;
		if (retry_after > ACP_RETRY_AFTER_MAX)
			retry_after = ACP_RETRY_AFTER_MAX;
		hold->result = KL_ONLINE_SERVER;
		hold->until = now;
		hold->until.tv_sec += (time_t)retry_after;
		memcpy(hold->detail, outcome->detail, sizeof(hold->detail));
	}

	/* Persists state, claims or forgotten refresh token before notifying clients. */
	if (need_save != 0) {
		error = ac_live_save(store, live, 0);
		if (error == ESTALE) {
			retry_waiters(store, waiters);
			return;
		}
		if (error != 0) {
			syslog(LOG_ERR, "could not save account state for user %lu: %s", (unsigned long)uid, strerror(error));
			live->dirty[index] = 1;
		}
	}
	if (changed != 0)
		ac_changed(store, uid);

	/* Answers all waiting client requests with the classified failure. */
	answer_waiters_end(waiters, outcome->result, outcome->detail[0] != '\0' ? outcome->detail : NULL, retry_after);
}

/* Applies a decoded Apple password re-verification outcome after a rejected serial. */
static void
finish_apple_check_outcome(
	struct ac_store *store,
	struct ac_refresh_job *job,
	const struct ac_job_outcome *outcome)
{
	struct ac_live *live;
	struct ac_account *account;
	struct ac_token *token;
	struct ac_hold *hold;
	struct ac_waiter *waiters;
	struct timespec now;
	time_t real_now;
	uid_t uid;
	uint64_t generation;
	uint32_t version;
	uint32_t retry_after;
	size_t index;
	int need_save;
	int changed;
	int clock_status;
	int error;

	/* Detaches job and waiters before touching state or retrying waiters. */
	uid = job->uid;
	generation = job->live_generation;
	version = job->account_version;
	waiters = job->waiters;
	job->waiters = NULL;
	job->waiters_tail = NULL;
	job_unlink(store->jobs, job);

	/* Re-checks that the user's file and account version still match. */
	error = ac_live_get(store, uid, &live);
	if (error != 0) {
		job_free(job);
		answer_waiters_end(waiters, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	account = ac_account_find(&live->user, job->account_id);
	if (live->generation != generation || account == NULL || account->version != version) {
		job_free(job);
		retry_waiters(store, waiters);
		return;
	}
	index = (size_t)(account - live->user.accounts);
	token = &live->tokens[index];
	hold = &live->holds[index];
	job_free(job);

	/* Samples clocks for the 5-minute check cooldown and failure holds. */
	clock_status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (clock_status != 0) {
		answer_waiters_end(waiters, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	real_now = time(NULL);

	/* IMAP accepted the password: start the 5-minute cooldown and return SERVER (300s). */
	if (outcome->result == KL_ONLINE_OK) {
		account->used = (int64_t)real_now;
		token->checked = now;
		token->has_checked = 1;
		hold->result = 0U;
		hold->detail[0] = '\0';
		answer_waiters_end(waiters, KL_ONLINE_SERVER, NULL, AC_REJECT_HOLD);
		return;
	}

	/* IMAP refused the password: wipe it, move the account to SIGN_IN, save and broadcast CHANGED. */
	if (outcome->result == KL_ONLINE_BAD_PASSWORD) {
		ac_token_clear(token);
		hold->result = 0U;
		hold->detail[0] = '\0';
		changed = 0;
		need_save = 0;
		if (account->state != KL_ONLINE_SIGN_IN) {
			account->state = KL_ONLINE_SIGN_IN;
			changed = 1;
			need_save = 1;
		}
		if (account->secret[0] != '\0') {
			pk_crypto_wipe(account->secret, sizeof(account->secret));
			need_save = 1;
		}
		if (need_save != 0) {
			error = ac_live_save(store, live, 0);
			if (error == ESTALE) {
				retry_waiters(store, waiters);
				return;
			}
			if (error != 0) {
				syslog(LOG_ERR, "could not save account state for user %lu: %s", (unsigned long)uid, strerror(error));
				live->dirty[index] = 1;
			}
		}
		if (changed != 0)
			ac_changed(store, uid);
		answer_waiters_end(waiters, KL_ONLINE_SIGN_IN, NULL, 0U);
		return;
	}

	/* Transport or IMAP server error: keep the password and state intact and apply hold. */
	retry_after = 0U;
	if (outcome->result == KL_ONLINE_OFFLINE) {
		hold->result = KL_ONLINE_OFFLINE;
		hold->until = now;
		hold->until.tv_sec += AC_OFFLINE_HOLD;
		hold->detail[0] = '\0';
	} else if (outcome->result == KL_ONLINE_SERVER) {
		retry_after = outcome->retry_after;
		if (retry_after < ACP_RETRY_AFTER_MIN)
			retry_after = 60U;
		if (retry_after > ACP_RETRY_AFTER_MAX)
			retry_after = ACP_RETRY_AFTER_MAX;
		hold->result = KL_ONLINE_SERVER;
		hold->until = now;
		hold->until.tv_sec += (time_t)retry_after;
		hold->detail[0] = '\0';
	}
	answer_waiters_end(waiters, outcome->result, NULL, retry_after);
}

/* Applies a decoded Apple sign-in worker outcome, saving the account atomically on success. */
static void
finish_apple_sign_in_outcome(
	struct ac_store *store,
	struct ac_refresh_job *job,
	const struct ac_job_outcome *outcome)
{
	struct ac_live *live;
	struct ac_account *account;
	struct ac_account *backup;
	struct ac_waiter *waiters;
	char target_id[ACP_ID_LEN + 1U];
	char saved_id[ACP_ID_LEN + 1U];
	char address[ACP_ADDRESS_MAX + 1U];
	char subject[ACP_SUBJECT_MAX + 1U];
	uid_t uid;
	uint32_t uses;
	uint32_t retry_after;
	size_t index;
	size_t name_length;
	time_t real_now;
	int has_target_id;
	int is_new;
	int differs;
	int error;

	/* Detaches job and copies metadata before releasing job. */
	uid = job->uid;
	has_target_id = job->has_target_id;
	uses = job->sign_in_uses;
	memcpy(target_id, job->account_id, sizeof(target_id));
	memcpy(address, job->address, sizeof(address));
	memcpy(subject, job->subject, sizeof(subject));
	waiters = job->waiters;
	job->waiters = NULL;
	job->waiters_tail = NULL;
	job_unlink(store->jobs, job);
	job_free(job);

	/* On verification failure, leave existing accounts and files untouched. */
	if (outcome->result != KL_ONLINE_OK) {
		retry_after = 0U;
		if (outcome->result == KL_ONLINE_SERVER) {
			retry_after = outcome->retry_after;
			if (retry_after < ACP_RETRY_AFTER_MIN)
				retry_after = 60U;
			if (retry_after > ACP_RETRY_AFTER_MAX)
				retry_after = ACP_RETRY_AFTER_MAX;
		}
		pk_crypto_wipe(address, sizeof(address));
		pk_crypto_wipe(subject, sizeof(subject));
		answer_waiters_end(waiters, outcome->result, NULL, retry_after);
		return;
	}

	/* Loads current user state for adding or updating the Apple account. */
	error = ac_live_get(store, uid, &live);
	if (error != 0) {
		pk_crypto_wipe(address, sizeof(address));
		pk_crypto_wipe(subject, sizeof(subject));
		answer_waiters_end(waiters, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Allocates rollback storage off the stack before mutating memory. */
	backup = malloc(sizeof(*backup));
	if (backup == NULL) {
		pk_crypto_wipe(address, sizeof(address));
		pk_crypto_wipe(subject, sizeof(subject));
		answer_waiters_end(waiters, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Selects the existing account (re-sign-in or same subject) or creates a new one. */
	is_new = 0;
	if (has_target_id != 0) {
		account = ac_account_find(&live->user, target_id);
		if (account == NULL) {
			free(backup);
			pk_crypto_wipe(address, sizeof(address));
			pk_crypto_wipe(subject, sizeof(subject));
			answer_waiters_end(waiters, KL_ONLINE_GONE, NULL, 0U);
			return;
		}
		if (account->service != KL_ONLINE_SERVICE_APPLE) {
			free(backup);
			pk_crypto_wipe(address, sizeof(address));
			pk_crypto_wipe(subject, sizeof(subject));
			answer_waiters_end(waiters, KL_ONLINE_FAILED, NULL, 0U);
			return;
		}
		if (account->subject[0] != '\0') {
			differs = strcmp(account->subject, subject);
			if (differs != 0) {
				free(backup);
				pk_crypto_wipe(address, sizeof(address));
				pk_crypto_wipe(subject, sizeof(subject));
				answer_waiters_end(waiters, KL_ONLINE_OTHER_ACCOUNT, NULL, 0U);
				return;
			}
		}
		memcpy(backup, account, sizeof(*backup));
	} else {
		account = ac_account_match(&live->user, KL_ONLINE_SERVICE_APPLE, subject);
		if (account != NULL) {
			memcpy(backup, account, sizeof(*backup));
		} else {
			if (live->user.account_count >= AC_ACCOUNTS_MAX) {
				free(backup);
				pk_crypto_wipe(address, sizeof(address));
				pk_crypto_wipe(subject, sizeof(subject));
				answer_waiters_end(waiters, KL_ONLINE_FULL, NULL, 0U);
				return;
			}
			error = ac_account_add(&live->user, &account);
			if (error != 0) {
				free(backup);
				pk_crypto_wipe(address, sizeof(address));
				pk_crypto_wipe(subject, sizeof(subject));
				answer_waiters_end(waiters, error == ENOSPC ? KL_ONLINE_FULL : KL_ONLINE_FAILED, NULL, 0U);
				return;
			}
			is_new = 1;
		}
	}

	/* Fills in the Apple account fields: subject is lowercased address, name is address (capped at ACP_NAME_MAX). */
	real_now = time(NULL);
	account->service = KL_ONLINE_SERVICE_APPLE;
	account->uses = uses;
	account->state = KL_ONLINE_OK;
	if (is_new != 0)
		account->created = (int64_t)real_now;
	account->used = (int64_t)real_now;
	memcpy(account->subject, subject, strlen(subject) + 1U);
	memcpy(account->address, address, strlen(address) + 1U);
	name_length = strlen(address);
	if (name_length > ACP_NAME_MAX)
		name_length = ACP_NAME_MAX;
	memcpy(account->name, address, name_length);
	account->name[name_length] = '\0';
	memcpy(account->user, outcome->user, strlen(outcome->user) + 1U);
	pk_crypto_wipe(account->secret, sizeof(account->secret));
	memcpy(account->secret, outcome->access, outcome->access_length + 1U);
	pk_crypto_wipe(account->claims, sizeof(account->claims));

	/* Saves the user's file (creating it if first account); rolls back memory on save failure. */
	error = ac_live_save(store, live, 1);
	if (error != 0) {
		if (error != ESTALE) {
			if (is_new != 0)
				ac_account_remove(&live->user, account);
			else
				memcpy(account, backup, sizeof(*backup));
		}
		pk_crypto_wipe(backup, sizeof(*backup));
		free(backup);
		pk_crypto_wipe(address, sizeof(address));
		pk_crypto_wipe(subject, sizeof(subject));
		answer_waiters_end(waiters, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Commits the new version, clears old serial/cooldown/holds and broadcasts CHANGED. */
	pk_crypto_wipe(backup, sizeof(*backup));
	free(backup);
	pk_crypto_wipe(address, sizeof(address));
	pk_crypto_wipe(subject, sizeof(subject));
	account->version++;
	if (account->version == 0U)
		account->version++;
	index = (size_t)(account - live->user.accounts);
	ac_token_clear(&live->tokens[index]);
	live->tokens[index].serial = 0U;
	live->holds[index].result = 0U;
	live->holds[index].detail[0] = '\0';
	live->dirty[index] = 0;
	memcpy(saved_id, account->id, sizeof(saved_id));
	ac_changed(store, uid);
	answer_waiters_end_id(waiters, KL_ONLINE_OK, saved_id);
}

/* Keeps what a finished page sign-in brought, or tells why it failed. */
static void
finish_page_sign_in_outcome(
	struct ac_store *store,
	struct ac_refresh_job *job,
	const struct ac_job_outcome *outcome)
{
	struct ac_signed_in signed_in;
	struct ac_waiter *waiters;
	char target_id[ACP_ID_LEN + 1U];
	char saved_id[ACP_ID_LEN + 1U];
	uid_t uid;
	uint32_t uses;
	uint32_t retry_after;
	unsigned service;
	unsigned result;
	int has_target_id;

	/* Detaches job and copies what keeping it needs before releasing it. */
	uid = job->uid;
	has_target_id = job->has_target_id;
	uses = job->sign_in_uses;
	service = job->service;
	memcpy(target_id, job->account_id, sizeof(target_id));
	waiters = job->waiters;
	job->waiters = NULL;
	job->waiters_tail = NULL;
	job_unlink(store->jobs, job);
	job_free(job);

	/* An administrator has to approve the program. */
	if (outcome->result == KL_ONLINE_ADMIN) {
		answer_waiters_admin(waiters, outcome->detail, outcome->admin_url);
		return;
	}

	/* Any other failure changes nothing. */
	if (outcome->result != KL_ONLINE_OK) {
		retry_after = 0U;
		if (outcome->result == KL_ONLINE_SERVER) {
			retry_after = outcome->retry_after;
			if (retry_after < ACP_RETRY_AFTER_MIN)
				retry_after = 60U;
			if (retry_after > ACP_RETRY_AFTER_MAX)
				retry_after = ACP_RETRY_AFTER_MAX;
		}
		answer_waiters_end(waiters, outcome->result, outcome->detail, retry_after);
		return;
	}

	/* A use nobody asked for means the worker's reply cannot be trusted. */
	if ((outcome->uses & ~uses) != 0U) {
		answer_waiters_end(waiters, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Keeps the account. */
	memset(&signed_in, 0, sizeof(signed_in));
	if (has_target_id != 0)
		signed_in.target_id = target_id;
	signed_in.service = service;
	signed_in.uses = outcome->uses;
	signed_in.subject = outcome->subject;
	signed_in.address = outcome->address;
	signed_in.name = outcome->name;
	signed_in.scopes = outcome->scopes;
	signed_in.refresh = outcome->refresh;
	signed_in.access = outcome->access;
	signed_in.access_length = outcome->access_length;
	signed_in.valid = outcome->valid;
	result = ac_sign_in_keep(store, uid, &signed_in, saved_id);
	if (result == KL_ONLINE_OK)
		answer_waiters_end_id(waiters, result, saved_id);
	else
		answer_waiters_end(waiters, result, NULL, 0U);
}

/* Reports 1 for the kinds that are a user's sign-in. */
static int
kind_is_sign_in(
	enum ac_job_kind kind)
{
	/* A password sign-in or a sign-in on a page. */
	if (kind == AC_JOB_KIND_APPLE_SIGN_IN || kind == AC_JOB_KIND_PAGE_SIGN_IN)
		return 1;

	/* A job that serves tokens. */
	return 0;
}

/*
 * Takes the user's one sign-in slot: holds the client's request as waiting,
 * ends any earlier sign-in of the same user and returns a new empty job, or
 * NULL after answering the request.
 */
static struct ac_refresh_job *
sign_in_begin(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request)
{
	struct ac_jobs *jobs;
	struct ac_refresh_job *existing;
	struct ac_refresh_job *job;
	struct ac_waiter *waiters;
	unsigned running_total;
	unsigned running_uid;
	unsigned queued;
	int error;

	/* Rejects a client that already has the maximum pending requests. */
	error = ac_connection_wait(connection, request);
	if (error != 0) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return NULL;
	}

	/* Initializes the store's job tracker on first use. */
	jobs = jobs_ensure(store);
	if (jobs == NULL) {
		(void)ac_connection_done(connection, request);
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return NULL;
	}

	/* At most one sign-in runs per user: cancel any earlier one immediately. */
	existing = job_find_sign_in(jobs, connection->uid);
	if (existing != NULL) {
		waiters = existing->waiters;
		existing->waiters = NULL;
		existing->waiters_tail = NULL;
		job_unlink(jobs, existing);
		job_free(existing);
		answer_waiters_end(waiters, KL_ONLINE_CANCELLED, NULL, 0U);
	}

	/* Enforces the global 64-entry job waiting queue cap when no worker slot is free now. */
	running_total = count_running_total(jobs);
	running_uid = count_running_uid(jobs, connection->uid);
	if (running_total >= AC_JOBS_MAX || running_uid >= AC_JOBS_USER_MAX) {
		queued = count_queued(jobs);
		if (queued >= AC_JOBS_QUEUE_MAX) {
			(void)ac_connection_done(connection, request);
			op_send_end(connection, request, KL_ONLINE_SERVER, NULL, 60U);
			return NULL;
		}
	}

	/* Allocates the sign-in job. */
	job = calloc(1U, sizeof(*job));
	if (job == NULL) {
		(void)ac_connection_done(connection, request);
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return NULL;
	}
	job->descriptor = -1;

	/* Succeeded: the caller fills the job and queues it. */
	return job;
}

/* Attaches the client's request to a new sign-in job and puts it in the queue. */
static void
sign_in_enqueue(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	struct ac_refresh_job *job,
	const char *target_id,
	uint32_t uses)
{
	struct ac_jobs *jobs;
	int error;

	/* Numbers the job and records who asks for what. */
	jobs = store->jobs;
	jobs->next_serial++;
	if (jobs->next_serial == 0U)
		jobs->next_serial++;
	job->state = AC_JOB_QUEUED;
	job->serial = jobs->next_serial;
	job->uid = connection->uid;
	if (target_id != NULL && target_id[0] != '\0') {
		job->has_target_id = 1;
		memcpy(job->account_id, target_id, ACP_ID_LEN + 1U);
	}
	job->sign_in_uses = uses;

	/* The client's request waits on the job. */
	error = job_add_waiter(job, connection, request, job->account_id, uses, 0U);
	if (error != 0) {
		job_free(job);
		(void)ac_connection_done(connection, request);
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	if (jobs->tail == NULL)
		jobs->head = job;
	else
		jobs->tail->next = job;
	jobs->tail = job;

	/* Launches immediately when a worker slot is available. */
	launch_queued(store);
}

/* Drops a job and answers all its requests with one result. */
static void
job_end_waiters(
	struct ac_store *store,
	struct ac_refresh_job *job,
	uint32_t result)
{
	struct ac_waiter *waiters;

	/* Detaches the waiting requests before the job goes. */
	waiters = job->waiters;
	job->waiters = NULL;
	job->waiters_tail = NULL;
	job_unlink(store->jobs, job);
	job_free(job);
	answer_waiters_end(waiters, result, NULL, 0U);
}

/* Answers every waiting request that an administrator has to approve, and frees the list. */
static void
answer_waiters_admin(
	struct ac_waiter *waiters,
	const char *detail,
	const char *admin_url)
{
	struct ac_waiter *waiter;
	struct ac_waiter *next;

	/* Answers each connected waiter and releases its waiting slot. */
	waiter = waiters;
	while (waiter != NULL) {
		next = waiter->next;
		if (waiter->connection->descriptor >= 0 && !waiter->connection->broken) {
			(void)ac_connection_done(waiter->connection, waiter->request);
			op_send_end_admin(waiter->connection, waiter->request, detail, admin_url);
		}
		free(waiter);
		waiter = next;
	}
}

/* Encodes an ACP_OP_JOB_SIGN_IN frame into an allocated buffer; account is the one signed in again, or NULL. */
static int
build_page_job_frame(
	const struct ac_refresh_job *job,
	const struct ac_account *account,
	unsigned char **out_buf,
	size_t *out_length)
{
	struct acp_writer writer;
	unsigned char *buffer;
	size_t length;

	/* Allocates one protocol frame buffer for the outgoing sign-in job. */
	buffer = malloc(ACP_FRAME_MAX);
	if (buffer == NULL)
		return ENOMEM;

	/* Encodes the service and uses; the known account names itself and sends back its claims. */
	acp_begin(&writer, buffer, ACP_FRAME_MAX, ACP_OP_JOB_SIGN_IN, job->serial);
	acp_put_u32(&writer, ACP_TAG_SERVICE, job->service);
	acp_put_u32(&writer, ACP_TAG_USES, job->sign_in_uses);
	if (job->page[0] != '\0')
		acp_put_text(&writer, ACP_TAG_PAGE, job->page);
	if (account != NULL && account->subject[0] != '\0')
		acp_put_text(&writer, ACP_TAG_SUBJECT, account->subject);
	if (account != NULL && account->address[0] != '\0')
		acp_put_text(&writer, ACP_TAG_ADDRESS, account->address);
	if (account != NULL && account->claims[0] != '\0')
		acp_put_text(&writer, ACP_TAG_CLAIMS, account->claims);
	length = acp_end(&writer);
	if (length == 0U) {
		pk_crypto_wipe(buffer, ACP_FRAME_MAX);
		free(buffer);
		return ENOSPC;
	}

	/* Succeeded: outgoing job frame ready. */
	*out_buf = buffer;
	*out_length = length;
	return 0;
}

/*
 * Hands the page a sign-in worker asked for to the waiting client and empties
 * the input for the worker's next frame: 0, or an errno value when the frame
 * was not one the job may send.
 */
static int
job_open_page(
	struct ac_refresh_job *job,
	const struct acp_header *header)
{
	struct acp_reader reader;
	struct acp_item item;
	struct ac_waiter *waiter;
	char *urls;
	char *admin_url;
	size_t body_length;
	int status;
	int error;

	/* Only a sign-in on a page opens one, and only once. */
	if (job->kind != AC_JOB_KIND_PAGE_SIGN_IN || job->opened != 0)
		return EPROTO;
	body_length = header->length - ACP_HEADER_SIZE;
	error = acp_check(header->op, job->in_buf + ACP_HEADER_SIZE, body_length);
	if (error != 0)
		return error;

	/* Copies the two URLs off the frame; both may be long. */
	urls = calloc(2U, ACP_URL_MAX + 1U);
	if (urls == NULL)
		return ENOMEM;
	admin_url = urls + ACP_URL_MAX + 1U;
	acp_read(&reader, job->in_buf + ACP_HEADER_SIZE, body_length);
	error = 0;
	for (;;) {
		status = acp_next(&reader, &item);
		if (status != 1)
			break;
		if (item.tag == ACP_TAG_URL)
			error = acp_text(&item, urls, ACP_URL_MAX + 1U);
		else if (item.tag == ACP_TAG_ADMIN_URL)
			error = acp_text(&item, admin_url, ACP_URL_MAX + 1U);
		if (error != 0)
			break;
	}
	if (status < 0)
		error = EPROTO;

	/* Gives the page to the client; its request stays waiting for the end. */
	if (error == 0) {
		for (waiter = job->waiters; waiter != NULL; waiter = waiter->next) {
			if (waiter->connection->descriptor >= 0 && !waiter->connection->broken)
				op_send_open(waiter->connection, waiter->request, urls, admin_url);
		}
		job->opened = 1;
		pk_crypto_wipe(job->in_buf, header->length);
		job->in_have = 0U;
	}
	pk_crypto_wipe(urls, 2U * (ACP_URL_MAX + 1U));
	free(urls);

	/* Reports whether the frame was taken. */
	if (error != 0)
		return error;

	/* Succeeded: the client has the page. */
	return 0;
}

/* Reads incoming bytes from one running worker socket and applies a complete JOB_RESULT. */
static void
job_read_in(
	struct ac_store *store,
	struct ac_refresh_job *job)
{
	struct acp_header header;
	struct ac_job_outcome *outcome;
	size_t wanted;
	ssize_t got;
	int error;

	/* Reads the 12-byte header first, then the remaining body bytes. */
	wanted = ACP_HEADER_SIZE;
	if (job->in_have >= ACP_HEADER_SIZE) {
		error = acp_header_read(job->in_buf, &header);
		if (error != 0) {
			finish_job_offline(store, job, 1);
			return;
		}
		wanted = header.length;
	}
	got = read(job->descriptor, job->in_buf + job->in_have, wanted - job->in_have);
	if (got < 0) {
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
			return;
		finish_job_offline(store, job, 1);
		return;
	}
	if (got == 0) {
		/* Worker socket closed before delivering a complete result frame. */
		finish_job_offline(store, job, 1);
		return;
	}
	job->in_have += (size_t)got;
	if (job->in_have < ACP_HEADER_SIZE)
		return;
	error = acp_header_read(job->in_buf, &header);
	if (error != 0) {
		finish_job_offline(store, job, 1);
		return;
	}
	if (job->in_have < header.length)
		return;

	/* A sign-in's page comes before its result; the job goes on. */
	if (header.op == ACP_OP_JOB_OPEN) {
		error = job_open_page(job, &header);
		if (error != 0)
			finish_job_offline(store, job, 1);
		return;
	}

	/* Validates the complete worker reply frame. */
	if (header.op != ACP_OP_JOB_RESULT) {
		finish_job_offline(store, job, 1);
		return;
	}
	error = acp_check(header.op, job->in_buf + ACP_HEADER_SIZE, header.length - ACP_HEADER_SIZE);
	if (error != 0) {
		finish_job_offline(store, job, 1);
		return;
	}

	/* Decodes the outcome off the stack, wipes the frame, and applies it. */
	outcome = calloc(1U, sizeof(*outcome));
	if (outcome == NULL) {
		finish_job_offline(store, job, 1);
		return;
	}
	error = parse_outcome(job->kind, job->in_buf + ACP_HEADER_SIZE, header.length - ACP_HEADER_SIZE, outcome);
	if (error != 0) {
		pk_crypto_wipe(outcome, sizeof(*outcome));
		free(outcome);
		finish_job_offline(store, job, 1);
		return;
	}
	if (job->kind == AC_JOB_KIND_APPLE_CHECK)
		finish_apple_check_outcome(store, job, outcome);
	else if (job->kind == AC_JOB_KIND_APPLE_SIGN_IN)
		finish_apple_sign_in_outcome(store, job, outcome);
	else if (job->kind == AC_JOB_KIND_PAGE_SIGN_IN)
		finish_page_sign_in_outcome(store, job, outcome);
	else
		finish_job_outcome(store, job, outcome);
	pk_crypto_wipe(outcome, sizeof(*outcome));
	free(outcome);
}

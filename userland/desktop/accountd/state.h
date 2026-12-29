/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What accountd's store holds in memory for each user it serves: the user's
 * accounts and named secrets as read from the user's file (vault.h), the
 * access tokens (which are never written anywhere), failure holds, and the
 * store's refresh job queue (refresh.c).
 *
 * A state is checked against the file on each request and read again when the
 * file changed under it, and it is wiped and dropped a while after the user's
 * last client went (while no worker job is running for that user).
 */

#ifndef ACCOUNTD_STATE_H
#define ACCOUNTD_STATE_H

#include "records.h"
#include "store.h"

#include <poll.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The seconds a user's state outlives the user's last client. */
#define AC_LIVE_SECONDS		60

/* A token with at most this many seconds left is renewed before it is given out. */
#define AC_TOKEN_MARGIN		300

/* The seconds a rejection-renewed token refuses another immediate rejection refresh. */
#define AC_REJECT_HOLD		300

/* The seconds an OFFLINE failure repeats without contacting the service again. */
#define AC_OFFLINE_HOLD		5

/* The most worker jobs running for one user, and queued across the whole daemon. */
#define AC_JOBS_USER_MAX	4U
#define AC_JOBS_QUEUE_MAX	64U

/*
 * The access token of one account.  value is NULL while there is none; serial
 * names the token, or the password, that was last given out, and is 0 before
 * one was.
 */
struct ac_token {
	char *value;
	size_t length;
	uint64_t serial;
	struct timespec good;		/* the end of its life, on CLOCK_MONOTONIC */
	time_t good_real;		/* the same end by the calendar, so that sleep counts */
	struct timespec given;		/* when the token was stored, on CLOCK_MONOTONIC */
	int renewed;			/* 1 when this token replaced one the service rejected */
	struct timespec checked;	/* when an Apple password last verified OK, on CLOCK_MONOTONIC */
	int has_checked;		/* 1 once checked holds a valid verification timestamp */
};

/* The answer repeated for a while after a refresh failed. */
struct ac_hold {
	uint32_t result;
	struct timespec until;		/* on CLOCK_MONOTONIC */
	char detail[129];
};

/*
 * One user being served.  tokens, holds and dirty go with the account at the
 * same place in user.accounts.  generation changes each time a state is loaded
 * so that an in-flight worker result cannot land on a reloaded file.
 */
struct ac_live {
	struct ac_user user;
	struct ac_token tokens[AC_ACCOUNTS_MAX];
	struct ac_hold holds[AC_ACCOUNTS_MAX];
	int dirty[AC_ACCOUNTS_MAX];	/* 1 when a secret update failed to save and must retry next refresh */
	uint64_t generation;
	struct ac_live *next;
	int unused;			/* no client of the user is connected */
	struct timespec unused_since;	/* on CLOCK_MONOTONIC, while unused */
};

/* Gives the user's state: reads the file, or finds the state and checks the file is the same; 0 or errno. */
int ac_live_get(struct ac_store *store, uid_t uid, struct ac_live **live);

/* Wipes and forgets the user's state, if there is one. */
void ac_live_drop(struct ac_store *store, uid_t uid);

/* Writes the state to the user's file (vault.h); on ESTALE the state is dropped and live is gone. */
int ac_live_save(struct ac_store *store, struct ac_live *live, int create);

/* Removes account at index atomically on disk and shifts parallel token/hold arrays; restores memory on save failure. */
int ac_live_remove_account(struct ac_store *store, struct ac_live *live, size_t index);

/* Sends one CHANGED to each of the user's clients that has listed. */
void ac_changed(struct ac_store *store, uid_t uid);

/* Drops the states unused for AC_LIVE_SECONDS; returns the milliseconds to the next such end, or -1. */
int ac_live_expire(struct ac_store *store, const struct timespec *now);

/* Returns the next non-zero token serial for store. */
uint64_t ac_store_next_serial(struct ac_store *store);

/* Wipes and clears the cached access token value while keeping its last serial. */
void ac_token_clear(struct ac_token *token);

/* Whole seconds a cached token still has by both clocks (sooner end wins). */
long ac_token_left_at(const struct ac_token *token, const struct timespec *steady_now, time_t real_now);

/* Reports 1 when token was renewed for a rejection less than AC_REJECT_HOLD seconds ago. */
int ac_token_refused_recently_at(const struct ac_token *token, const struct timespec *steady_now);

/* Reports 1 when an Apple password was verified OK less than AC_REJECT_HOLD seconds ago. */
int ac_token_checked_recently_at(const struct ac_token *token, const struct timespec *steady_now);

/* Reports 1 while hold is active at steady_now, setting *retry_after (1..600) for SERVER holds. */
int ac_hold_active_at(const struct ac_hold *hold, const struct timespec *steady_now, uint32_t *retry_after);

/* Starts or joins a token refresh job for one account and queues the client's waiting request. */
void ac_refresh_request(struct ac_store *store, struct ac_connection *connection, uint32_t request, struct ac_live *live, size_t index, uint32_t use, uint64_t rejected, int for_rejected);

/* Starts or joins an Apple password re-verification job for a rejected serial. */
void ac_apple_check_request(struct ac_store *store, struct ac_connection *connection, uint32_t request, struct ac_live *live, size_t index, uint32_t use, uint64_t rejected);

/* Starts an Apple password sign-in job, cancelling any earlier sign-in of the same user. */
void ac_apple_sign_in_request(struct ac_store *store, struct ac_connection *connection, uint32_t request, const char *target_id, uint32_t uses, const char *address, const char *subject, const char *password);

/* Starts a sign-in to a service with a page, cancelling any earlier sign-in of the same user. */
void ac_page_sign_in_request(struct ac_store *store, struct ac_connection *connection, uint32_t request, const char *target_id, unsigned service, uint32_t uses, const char *page);

/* Closes all running or queued jobs for an account being removed and answers their waiters with GONE. */
void ac_refresh_remove_account(struct ac_store *store, uid_t uid, const char *account_id);

/* Detaches one cancelled request from any refresh job it was waiting on. */
void ac_refresh_cancel_request(struct ac_store *store, struct ac_connection *connection, uint32_t request);

/* Detaches every waiting request belonging to a closing connection (jobs keep running). */
void ac_refresh_drop_connection(struct ac_store *store, struct ac_connection *connection);

/* Reports 1 when store currently has any running or queued job for uid. */
int ac_refresh_has_uid(const struct ac_store *store, uid_t uid);

/* Adds poll entries for running worker job sockets; returns the count appended. */
size_t ac_refresh_poll_fill(struct ac_store *store, struct pollfd *watched, size_t max_entries);

/* Processes ready worker job sockets and starts queued jobs when slots free up. */
void ac_refresh_poll_handle(struct ac_store *store, const struct pollfd *watched, size_t count);

/* Adjusts the poll timeout when queued jobs are waiting to retry submission. */
int ac_refresh_poll_timeout(const struct ac_store *store, int current_timeout);

/* Closes all running jobs and frees store->jobs. */
void ac_refresh_shutdown(struct ac_store *store);

#ifdef __cplusplus
}
#endif

#endif

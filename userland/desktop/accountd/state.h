/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What accountd's store holds in memory for each user it serves: the user's
 * accounts and named secrets as read from the user's file (vault.h), and the
 * access tokens, which are never written anywhere.
 *
 * A state is checked against the file on each request and read again when the
 * file changed under it, and it is wiped and dropped a while after the user's
 * last client went.
 */

#ifndef ACCOUNTD_STATE_H
#define ACCOUNTD_STATE_H

#include "records.h"
#include "store.h"

#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The seconds a user's state outlives the user's last client. */
#define AC_LIVE_SECONDS		60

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
	struct timespec given;
	int renewed;
};

/* The answer repeated for a while after a refresh failed. */
struct ac_hold {
	uint32_t result;
	struct timespec until;		/* on CLOCK_MONOTONIC */
};

/*
 * One user being served.  tokens and holds go with the account at the same
 * place in user.accounts.
 */
struct ac_live {
	struct ac_user user;
	struct ac_token tokens[AC_ACCOUNTS_MAX];
	struct ac_hold holds[AC_ACCOUNTS_MAX];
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

/* Sends one CHANGED to each of the user's clients that has listed. */
void ac_changed(struct ac_store *store, uid_t uid);

/* Drops the states unused for AC_LIVE_SECONDS; returns the milliseconds to the next such end, or -1. */
int ac_live_expire(struct ac_store *store, const struct timespec *now);

#ifdef __cplusplus
}
#endif

#endif

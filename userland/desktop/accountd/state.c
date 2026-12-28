/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The states of the users accountd's store serves (state.h).
 *
 * A state belongs to one uid and one login name, the pair the user's file is
 * sealed to.  Before each use the file is looked at again: a file that was
 * removed (the user was deleted), replaced or made since drops the state, so
 * that nothing is written back over it and no token of it is given out.
 */

#include "state.h"
#include "protocol.h"
#include "vault.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

static struct ac_live *live_find(struct ac_store *store, uid_t uid);
static void live_free(struct ac_live *live);
static int live_in_use(const struct ac_store *store, uid_t uid);
static long live_left(const struct ac_live *live, const struct timespec *now);

/*
 * Gives the state of a user, reading the user's file when there is no state or
 * the file is not the one the state came from.
 *
 * The listed clients are told of a change when a state had to be dropped.
 * Returns 0 with the state, or the errno of a user without a name or of a
 * file that could not be read, and then no state is kept.
 */
int
ac_live_get(
	struct ac_store *store,
	uid_t uid,
	struct ac_live **live)
{
	struct ac_live *held;
	struct passwd *account;
	int differs;
	int error;

	/* The name the user's file is sealed to. */
	errno = 0;
	account = getpwuid(uid);
	if (account == NULL) {
		error = errno;
		if (error == 0)
			error = ENOENT;
		syslog(LOG_WARNING, "user %lu has no name in the password file", (unsigned long)uid);
		ac_live_drop(store, uid);
		return error;
	}

	/* A state held already is used while its file and name are unchanged. */
	held = live_find(store, uid);
	if (held != NULL) {
		error = ac_vault_same(store->users, &held->user);
		differs = strcmp(held->user.login, account->pw_name);
		if (error == 0 && differs == 0) {
			*live = held;
			return 0;
		}

		/* What the user's clients were told before may be gone. */
		ac_live_drop(store, uid);
		ac_changed(store, uid);
		if (error != 0 && error != ESTALE)
			return error;
	}

	/* Reads the file into a new state. */
	held = calloc(1, sizeof(*held));
	if (held == NULL)
		return ENOMEM;
	error = ac_vault_read(store->users, store->key, uid, account->pw_name, &held->user);
	if (error != 0) {
		free(held);
		return error;
	}
	held->next = store->lives;
	store->lives = held;

	/* Succeeded: the state is the file's. */
	*live = held;
	return 0;
}

/*
 * Wipes and forgets the state of a user, with its tokens.
 */
void
ac_live_drop(
	struct ac_store *store,
	uid_t uid)
{
	struct ac_live **link;
	struct ac_live *live;

	/* Takes the user's state off the list. */
	for (link = &store->lives; *link != NULL; link = &(*link)->next) {
		live = *link;
		if (live->user.uid != uid)
			continue;
		*link = live->next;
		live_free(live);
		return;
	}
}

/*
 * Writes a state to the user's file, creating it only when create is set.
 *
 * Returns what ac_vault_write returns.  On ESTALE the file is not the state's
 * any more: the state is dropped, the listed clients are told, and the caller
 * must not use live again.  On any other failure the state is kept, though the
 * file does not hold it.
 */
int
ac_live_save(
	struct ac_store *store,
	struct ac_live *live,
	int create)
{
	uid_t uid;
	int error;

	/* Writes the state over the file it came from. */
	uid = live->user.uid;
	error = ac_vault_write(store->users, store->key, &live->user, create);
	if (error == ESTALE) {
		ac_live_drop(store, uid);
		ac_changed(store, uid);
	}

	/* Reports how the write went. */
	return error;
}

/*
 * Sends one CHANGED to each client of a user that has asked for a list, unless
 * one was sent since that list.
 */
void
ac_changed(
	struct ac_store *store,
	uid_t uid)
{
	struct ac_connection *connection;
	struct acp_writer writer;
	unsigned char frame[ACP_HEADER_SIZE];
	size_t length;
	size_t i;

	/* The frame is the same for every client: a header of request 0. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_CHANGED, 0);
	length = acp_end(&writer);
	if (length == 0)
		return;

	/* Every client of the user that listed and was not told yet. */
	for (i = 0; i < AC_CONNECTIONS_MAX; i++) {
		connection = &store->connections[i];
		if (connection->descriptor < 0 || connection->uid != uid)
			continue;
		if (!connection->listed || connection->told || connection->broken)
			continue;
		connection->told = 1;
		ac_connection_send(connection, frame, length);
	}
}

/*
 * Drops the states whose users had no client for AC_LIVE_SECONDS.
 *
 * now is CLOCK_MONOTONIC.  Returns the milliseconds until the next state is
 * due, or -1 when none is waiting.
 */
int
ac_live_expire(
	struct ac_store *store,
	const struct timespec *now)
{
	struct ac_live **link;
	struct ac_live *live;
	long left;
	long next;
	int used;

	/* Looks at every state, dropping those due. */
	next = -1;
	link = &store->lives;
	while (*link != NULL) {
		live = *link;

		/* A state in use waits for nothing. */
		used = live_in_use(store, live->user.uid);
		if (used) {
			live->unused = 0;
			link = &live->next;
			continue;
		}

		/* The first time without a client starts its while. */
		if (!live->unused) {
			live->unused = 1;
			live->unused_since = *now;
		}

		/* Drops a state whose while is over. */
		left = live_left(live, now);
		if (left <= 0) {
			*link = live->next;
			live_free(live);
			continue;
		}

		/* The soonest of the others. */
		if (next < 0 || left < next)
			next = left;
		link = &live->next;
	}

	/* Succeeded: the time to the next end, if any. */
	return (int)next;
}

/* The state of a user, or NULL. */
static struct ac_live *
live_find(
	struct ac_store *store,
	uid_t uid)
{
	struct ac_live *live;

	/* Walks the states. */
	for (live = store->lives; live != NULL; live = live->next) {
		if (live->user.uid == uid)
			return live;
	}

	/* Reports that the user has none. */
	return NULL;
}

/* Wipes a state's tokens and accounts and releases it. */
static void
live_free(
	struct ac_live *live)
{
	size_t i;

	/* The access tokens. */
	for (i = 0; i < AC_ACCOUNTS_MAX; i++) {
		if (live->tokens[i].value == NULL)
			continue;
		pk_crypto_wipe(live->tokens[i].value, live->tokens[i].length);
		free(live->tokens[i].value);
	}

	/* The accounts and secrets, then the room itself. */
	ac_user_free(&live->user);
	pk_crypto_wipe(live, sizeof(*live));
	free(live);
}

/* Whether a client of the user is connected. */
static int
live_in_use(
	const struct ac_store *store,
	uid_t uid)
{
	size_t i;

	/* Walks the clients. */
	for (i = 0; i < AC_CONNECTIONS_MAX; i++) {
		if (store->connections[i].descriptor < 0)
			continue;
		if (store->connections[i].uid == uid)
			return 1;
	}

	/* Reports that none is. */
	return 0;
}

/* The milliseconds an unused state still has. */
static long
live_left(
	const struct ac_live *live,
	const struct timespec *now)
{
	long passed;

	/* The time since the last client went. */
	passed = (long)(now->tv_sec - live->unused_since.tv_sec) * 1000 +
		 (now->tv_nsec - live->unused_since.tv_nsec) / 1000000;

	/* Succeeded: what is left of the while. */
	return AC_LIVE_SECONDS * 1000L - passed;
}

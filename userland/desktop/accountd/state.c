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

	/* Reads the file into a new state with a fresh generation number. */
	held = calloc(1, sizeof(*held));
	if (held == NULL)
		return ENOMEM;
	error = ac_vault_read(store->users, store->key, uid, account->pw_name, &held->user);
	if (error != 0) {
		free(held);
		return error;
	}

	/* Generation distinguishes a reloaded state from any earlier one even when versions reset. */
	store->live_generation++;
	if (store->live_generation == 0U)
		store->live_generation++;
	held->generation = store->live_generation;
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
	if (error != 0)
		return error;

	/* Succeeded: the state is saved on disk. */
	return 0;
}

/*
 * Removes the account at index from live and saves the updated user file.
 *
 * If saving fails with an error other than ESTALE, the account array is
 * restored to its exact prior state and none of the parallel token, hold or
 * dirty entries are touched.  On success, the removed account's cached token
 * and secret material are wiped and the parallel arrays shift to match.
 */
int
ac_live_remove_account(
	struct ac_store *store,
	struct ac_live *live,
	size_t index)
{
	struct ac_account *backup;
	size_t after;
	int error;

	/* Refuses an out-of-range account slot. */
	if (live == NULL || index >= live->user.account_count)
		return EINVAL;

	/* Backs up the account off the stack so a save failure restores memory cleanly. */
	backup = malloc(sizeof(*backup));
	if (backup == NULL)
		return ENOMEM;
	memcpy(backup, &live->user.accounts[index], sizeof(*backup));

	/* Temporarily removes the account from live->user and writes the file. */
	after = live->user.account_count - index - 1U;
	if (after != 0U)
		memmove(&live->user.accounts[index], &live->user.accounts[index + 1U], after * sizeof(*live->user.accounts));
	live->user.account_count--;
	pk_crypto_wipe(&live->user.accounts[live->user.account_count], sizeof(*live->user.accounts));

	error = ac_live_save(store, live, 0);
	if (error == ESTALE) {
		/* ac_live_save already dropped live and notified listed clients. */
		pk_crypto_wipe(backup, sizeof(*backup));
		free(backup);
		return ESTALE;
	}
	if (error != 0) {
		/* Restores the account array identically because the file kept the old state. */
		if (after != 0U)
			memmove(&live->user.accounts[index + 1U], &live->user.accounts[index], after * sizeof(*live->user.accounts));
		memcpy(&live->user.accounts[index], backup, sizeof(*backup));
		live->user.account_count++;
		pk_crypto_wipe(backup, sizeof(*backup));
		free(backup);
		return error;
	}

	/* Wipes the backup now that the removal is durable on disk. */
	pk_crypto_wipe(backup, sizeof(*backup));
	free(backup);

	/* Wipes the removed account's cached token and shifts parallel per-account metadata down. */
	ac_token_clear(&live->tokens[index]);
	pk_crypto_wipe(&live->tokens[index], sizeof(live->tokens[index]));
	pk_crypto_wipe(&live->holds[index], sizeof(live->holds[index]));
	live->dirty[index] = 0;
	if (after != 0U) {
		memmove(&live->tokens[index], &live->tokens[index + 1U], after * sizeof(live->tokens[0]));
		memmove(&live->holds[index], &live->holds[index + 1U], after * sizeof(live->holds[0]));
		memmove(&live->dirty[index], &live->dirty[index + 1U], after * sizeof(live->dirty[0]));
	}
	pk_crypto_wipe(&live->tokens[live->user.account_count], sizeof(live->tokens[0]));
	pk_crypto_wipe(&live->holds[live->user.account_count], sizeof(live->holds[0]));
	live->dirty[live->user.account_count] = 0;

	/* Succeeded: account removed from disk and memory. */
	return 0;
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
 * Drops the states whose users had no client and no running job for
 * AC_LIVE_SECONDS.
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

		/* A state with a connected client or active job stays alive. */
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

/*
 * Returns the next non-zero token serial number for store.
 */
uint64_t
ac_store_next_serial(
	struct ac_store *store)
{
	/* Counts on from the random start, skipping 0 which means no rejected serial. */
	store->serial++;
	if (store->serial == 0U)
		store->serial++;

	/* Succeeded: the fresh token serial. */
	return store->serial;
}

/*
 * Wipes and releases the cached access token bytes while preserving serial.
 */
void
ac_token_clear(
	struct ac_token *token)
{
	/* Wipes and frees the cached secret when present. */
	if (token->value != NULL) {
		pk_crypto_wipe(token->value, token->length);
		free(token->value);
		token->value = NULL;
	}

	/* Resets validity fields so the slot is treated as uncached. */
	token->length = 0U;
	token->good.tv_sec = 0;
	token->good.tv_nsec = 0;
	token->good_real = 0;
	token->given.tv_sec = 0;
	token->given.tv_nsec = 0;
	token->renewed = 0;
	token->checked.tv_sec = 0;
	token->checked.tv_nsec = 0;
	token->has_checked = 0;
}

/*
 * Computes the whole seconds a token still has remaining at steady_now and
 * real_now, taking the sooner of the monotonic and calendar expiry times.
 */
long
ac_token_left_at(
	const struct ac_token *token,
	const struct timespec *steady_now,
	time_t real_now)
{
	long steady;
	long calendar;

	/* Without a cached value or steady clock sample, nothing remains. */
	if (token == NULL || token->value == NULL || steady_now == NULL)
		return 0;

	/* What is left on the monotonic clock, counting only whole remaining seconds. */
	steady = (long)(token->good.tv_sec - steady_now->tv_sec);
	if (steady_now->tv_nsec > token->good.tv_nsec)
		steady--;

	/* What is left by the calendar clock, which advances across system sleep. */
	calendar = (long)(token->good_real - real_now);

	/* Succeeded: the sooner of the two remaining lifetimes, floored at 0. */
	if (calendar < steady)
		steady = calendar;
	if (steady < 0)
		steady = 0;
	return steady;
}

/*
 * Reports whether token was handed out as a replacement for a rejected token
 * fewer than AC_REJECT_HOLD seconds before steady_now.
 */
int
ac_token_refused_recently_at(
	const struct ac_token *token,
	const struct timespec *steady_now)
{
	long elapsed;

	/* Only a replacement token triggers the five-minute rejection cooldown. */
	if (token == NULL || token->value == NULL || token->renewed == 0 || steady_now == NULL)
		return 0;

	/* Whole seconds elapsed on the monotonic clock since the replacement was stored. */
	elapsed = (long)(steady_now->tv_sec - token->given.tv_sec);
	if (steady_now->tv_nsec < token->given.tv_nsec)
		elapsed--;
	if (elapsed < AC_REJECT_HOLD)
		return 1;

	/* Cooldown has passed. */
	return 0;
}

/*
 * Reports whether an Apple account's password was verified valid over IMAP
 * fewer than AC_REJECT_HOLD seconds before steady_now.
 */
int
ac_token_checked_recently_at(
	const struct ac_token *token,
	const struct timespec *steady_now)
{
	long elapsed;

	/* No cooldown before a verification has succeeded. */
	if (token == NULL || token->has_checked == 0 || steady_now == NULL)
		return 0;

	/* Whole seconds elapsed on the monotonic clock since the verification succeeded. */
	elapsed = (long)(steady_now->tv_sec - token->checked.tv_sec);
	if (steady_now->tv_nsec < token->checked.tv_nsec)
		elapsed--;
	if (elapsed < AC_REJECT_HOLD)
		return 1;

	/* Cooldown has passed. */
	return 0;
}

/*
 * Reports whether a failure hold is still active at steady_now, and stores
 * the remaining seconds (clamped to 1..600) in *retry_after when requested.
 */
int
ac_hold_active_at(
	const struct ac_hold *hold,
	const struct timespec *steady_now,
	uint32_t *retry_after)
{
	long remaining;

	/* Inactive when no hold result was recorded. */
	if (hold == NULL || hold->result == 0U || steady_now == NULL)
		return 0;

	/* Expired once steady_now reaches or passes hold->until. */
	if (steady_now->tv_sec > hold->until.tv_sec)
		return 0;
	if (steady_now->tv_sec == hold->until.tv_sec && steady_now->tv_nsec >= hold->until.tv_nsec)
		return 0;

	/* Computes remaining whole seconds rounded up, clamped to protocol Retry-After bounds. */
	if (retry_after != NULL) {
		remaining = (long)(hold->until.tv_sec - steady_now->tv_sec);
		if (hold->until.tv_nsec > steady_now->tv_nsec)
			remaining++;
		if (remaining < (long)ACP_RETRY_AFTER_MIN)
			remaining = (long)ACP_RETRY_AFTER_MIN;
		if (remaining > (long)ACP_RETRY_AFTER_MAX)
			remaining = (long)ACP_RETRY_AFTER_MAX;
		*retry_after = (uint32_t)remaining;
	}

	/* Succeeded: hold is still in effect. */
	return 1;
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
	for (i = 0; i < AC_ACCOUNTS_MAX; i++)
		ac_token_clear(&live->tokens[i]);

	/* The accounts and secrets, then the room itself. */
	ac_user_free(&live->user);
	pk_crypto_wipe(live, sizeof(*live));
	free(live);
}

/* Whether a client of the user is connected or a refresh job for the user is active. */
static int
live_in_use(
	const struct ac_store *store,
	uid_t uid)
{
	size_t i;
	int active_job;

	/* Walks the clients. */
	for (i = 0; i < AC_CONNECTIONS_MAX; i++) {
		if (store->connections[i].descriptor < 0)
			continue;
		if (store->connections[i].uid == uid)
			return 1;
	}

	/* Keeps the state while a job for this user is running or queued. */
	active_job = ac_refresh_has_uid(store, uid);
	if (active_job != 0)
		return 1;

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

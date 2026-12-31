/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd's keeping of a finished sign-in (keep.h).
 *
 * The account is changed in memory, the user's file is written, and only then
 * are the new access token cached and the user's clients told.  When the file
 * cannot be written the account in memory is put back as it was, so that a
 * sign-in either is kept whole or leaves nothing.
 */

#include "keep.h"
#include "protocol.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <keiland/keiland_online_account.h>

static unsigned account_of_sign_in(struct ac_live *live, const struct ac_signed_in *signed_in, struct ac_account **account, int *is_new);
static void fill_account(struct ac_account *account, const struct ac_signed_in *signed_in, int is_new, time_t real_now);

/*
 * Saves a finished sign-in as one of the user's accounts.  A sign-in to an
 * account named by target_id updates it when the same person signed in; one
 * without it updates the account of the same person, or adds one.  Returns
 * KL_ONLINE_OK with id, or how it ended, with nothing changed.
 */
unsigned
ac_sign_in_keep(
	struct ac_store *store,
	uid_t uid,
	const struct ac_signed_in *signed_in,
	char id[33])
{
	struct ac_live *live;
	struct ac_account *account;
	struct ac_account *backup;
	struct ac_token *token;
	struct timespec now;
	time_t real_now;
	char *copied;
	size_t index;
	unsigned result;
	int is_new;
	int status;
	int error;

	/* Takes the memory and the time first, so that a lack of either changes nothing. */
	id[0] = '\0';
	backup = NULL;
	copied = malloc(signed_in->access_length + 1U);
	if (copied == NULL)
		return KL_ONLINE_FAILED;
	memcpy(copied, signed_in->access, signed_in->access_length);
	copied[signed_in->access_length] = '\0';
	result = KL_ONLINE_FAILED;
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		goto done;
	real_now = time(NULL);

	/* Loads the user's state and keeps a copy of the account for the way back. */
	error = ac_live_get(store, uid, &live);
	if (error != 0)
		goto done;
	backup = malloc(sizeof(*backup));
	if (backup == NULL)
		goto done;
	result = account_of_sign_in(live, signed_in, &account, &is_new);
	if (result != KL_ONLINE_OK)
		goto done;
	memcpy(backup, account, sizeof(*backup));

	/* Writes the account and the user's file. */
	fill_account(account, signed_in, is_new, real_now);
	error = ac_live_save(store, live, 1);
	if (error != 0) {
		/* A stale file drops the state, so there is nothing to put back. */
		if (error != ESTALE) {
			if (is_new != 0)
				ac_account_remove(&live->user, account);
			else
				memcpy(account, backup, sizeof(*backup));
		}
		result = KL_ONLINE_FAILED;
		goto done;
	}

	/* A new version makes any refresh still in flight drop its result. */
	account->version++;
	if (account->version == 0U)
		account->version++;

	/* Caches the access token, so that the first use needs no refresh. */
	index = (size_t)(account - live->user.accounts);
	token = &live->tokens[index];
	ac_token_clear(token);
	token->value = copied;
	token->length = signed_in->access_length;
	token->serial = ac_store_next_serial(store);
	token->good = now;
	token->good.tv_sec += (time_t)signed_in->valid;
	token->good_real = real_now + (time_t)signed_in->valid;
	token->given = now;
	token->renewed = 0;
	copied = NULL;
	live->holds[index].result = 0U;
	live->holds[index].detail[0] = '\0';
	live->dirty[index] = 0;
	memcpy(id, account->id, ACP_ID_LEN + 1U);
	ac_changed(store, uid);
	result = KL_ONLINE_OK;

done:
	/* Wipes the copies this call still holds. */
	if (backup != NULL) {
		pk_crypto_wipe(backup, sizeof(*backup));
		free(backup);
	}
	if (copied != NULL) {
		pk_crypto_wipe(copied, signed_in->access_length + 1U);
		free(copied);
	}

	/* Reports how the sign-in was kept. */
	return result;
}

/*
 * Finds the account a sign-in belongs to, adding one for a new person:
 * KL_ONLINE_OK with account and is_new, or why it cannot be kept.
 */
static unsigned
account_of_sign_in(
	struct ac_live *live,
	const struct ac_signed_in *signed_in,
	struct ac_account **account,
	int *is_new)
{
	struct ac_account *found;
	int differs;
	int error;

	/* The account the client named has to be there, of the service, and of the same person. */
	*is_new = 0;
	if (signed_in->target_id != NULL) {
		found = ac_account_find(&live->user, signed_in->target_id);
		if (found == NULL)
			return KL_ONLINE_GONE;
		if (found->service != signed_in->service)
			return KL_ONLINE_FAILED;
		if (found->subject[0] != '\0') {
			differs = strcmp(found->subject, signed_in->subject);
			if (differs != 0)
				return KL_ONLINE_OTHER_ACCOUNT;
		}
		*account = found;
		return KL_ONLINE_OK;
	}

	/* The same person signed in again updates the account there is. */
	found = ac_account_match(&live->user, signed_in->service, signed_in->subject);
	if (found != NULL) {
		*account = found;
		return KL_ONLINE_OK;
	}

	/* A new person takes a new account, when there is room. */
	if (live->user.account_count >= AC_ACCOUNTS_MAX)
		return KL_ONLINE_FULL;
	error = ac_account_add(&live->user, account);
	if (error == ENOSPC)
		return KL_ONLINE_FULL;
	if (error != 0)
		return KL_ONLINE_FAILED;
	*is_new = 1;

	/* Succeeded: a new account waits to be filled. */
	return KL_ONLINE_OK;
}

/* Writes what the sign-in brought into the account. */
static void
fill_account(
	struct ac_account *account,
	const struct ac_signed_in *signed_in,
	int is_new,
	time_t real_now)
{
	/* What the account is and whom it belongs to. */
	account->service = signed_in->service;
	account->uses = signed_in->uses;
	account->state = KL_ONLINE_OK;
	if (is_new != 0)
		account->created = (int64_t)real_now;
	account->used = (int64_t)real_now;
	memcpy(account->subject, signed_in->subject, strlen(signed_in->subject) + 1U);
	memcpy(account->address, signed_in->address, strlen(signed_in->address) + 1U);
	memcpy(account->name, signed_in->name, strlen(signed_in->name) + 1U);
	memcpy(account->scopes, signed_in->scopes, strlen(signed_in->scopes) + 1U);

	/* The refresh token replaces the old secret; what was to be sent back once has been sent. */
	pk_crypto_wipe(account->secret, sizeof(account->secret));
	memcpy(account->secret, signed_in->refresh, strlen(signed_in->refresh) + 1U);
	pk_crypto_wipe(account->claims, sizeof(account->claims));
	pk_crypto_wipe(account->user, sizeof(account->user));
}

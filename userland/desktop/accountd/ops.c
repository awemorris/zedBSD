/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests of accountd's clients (ops.h).
 *
 * Every request works on the state of the connection's own user (state.h), so
 * no request can name another user.  A list and a cached token are answered
 * from the state; an expired or rejected OAuth token starts or joins a single
 * background refresh job (refresh.c); a named secret is saved, given or erased
 * in the user's file.  Signing in, changing an account's uses and removing an
 * account are not done yet.
 *
 * Answers are put together in one buffer, which is wiped after each, since
 * they may carry secrets.
 */

#include "ops.h"
#include "state.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <string.h>
#include <time.h>

#include <keiland/keiland_online_account.h>

/* The uses a service can be put to. */
#define AC_OFFERED_ALL		(KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR | KL_ONLINE_USE_STORAGE)
#define AC_OFFERED_APPLE	(KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR)

/*
 * The room an answer is put together in.  The store runs one request at a
 * time, and each answer is wiped once it has been sent or queued.
 */
static unsigned char answer_frame[ACP_FRAME_MAX];

static void run_list(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static void run_token(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static void run_cancel(struct ac_store *store, struct ac_connection *connection, uint32_t request);
static void run_secret_save(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static void run_secret_load(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static void run_secret_erase(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static void put_account(struct acp_writer *writer, const struct ac_account *account);
static void send_answer(struct ac_connection *connection, struct acp_writer *writer);
static void send_secret_end(struct ac_connection *connection, uint32_t request, uint32_t number);
static uint32_t protocol_error(int error);
static int find_item(const void *body, size_t length, uint16_t tag, struct acp_item *item);
static uint32_t item_number(const void *body, size_t length, uint16_t tag);
static uint64_t item_wide(const void *body, size_t length, uint16_t tag);
static int item_text(const void *body, size_t length, uint16_t tag, char *text, size_t size);

/*
 * Carries out one request and answers it, or marks the connection broken.
 */
void
op_run(
	struct ac_store *store,
	struct ac_connection *connection,
	const struct acp_header *header,
	const void *body,
	size_t length)
{
	/* The operation of the frame. */
	switch (header->op) {
	case ACP_OP_LIST:
		run_list(store, connection, header->request, body, length);
		break;
	case ACP_OP_TOKEN:
		run_token(store, connection, header->request, body, length);
		break;
	case ACP_OP_CANCEL:
		run_cancel(store, connection, header->request);
		break;
	case ACP_OP_SECRET_SAVE:
		run_secret_save(store, connection, header->request, body, length);
		break;
	case ACP_OP_SECRET_LOAD:
		run_secret_load(store, connection, header->request, body, length);
		break;
	case ACP_OP_SECRET_ERASE:
		run_secret_erase(store, connection, header->request, body, length);
		break;
	default:
		/* Signing in, the uses, removing, and operations this version does not know. */
		op_send_end(connection, header->request, KL_ONLINE_FAILED, NULL, 0U);
		break;
	}
}

/*
 * Evaluates a TOKEN request for one account from the beginning.
 *
 * Used both when a client first asks for a token and when an in-flight
 * refresh's result is discarded because the account's version or file changed.
 */
void
op_token_serve(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const char *id,
	uint32_t use,
	uint64_t rejected)
{
	const struct ac_account *account;
	struct ac_token *token;
	struct ac_hold *hold;
	struct ac_live *live;
	struct timespec now;
	time_t real_now;
	uint32_t retry_after;
	size_t index;
	long left;
	int status;
	int recent;
	int held;
	int for_rejected;
	int error;

	/* Ignores a connection that closed or broke before a retried request ran. */
	if (connection->descriptor < 0 || connection->broken)
		return;

	/* The account, among the user's own. */
	error = ac_live_get(store, connection->uid, &live);
	if (error != 0) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	account = ac_account_find(&live->user, id);
	if (account == NULL) {
		op_send_end(connection, request, KL_ONLINE_GONE, NULL, 0U);
		return;
	}

	/* The user's choice of uses, then the account's state. */
	if ((account->uses & use) == 0U) {
		op_send_end(connection, request, KL_ONLINE_USE_OFF, NULL, 0U);
		return;
	}

	/* An account that is not in order gives nothing until the user signs in again. */
	if (account->state != KL_ONLINE_OK) {
		op_send_end(connection, request, KL_ONLINE_SIGN_IN, NULL, 0U);
		return;
	}
	index = (size_t)(account - live->user.accounts);
	token = &live->tokens[index];
	hold = &live->holds[index];

	/* A service with a password gives the one it keeps, unless that very one was refused. */
	if (account->service == KL_ONLINE_SERVICE_APPLE) {
		/* Without a password kept, only signing in again gives one. */
		if (account->secret[0] == '\0') {
			op_send_end(connection, request, KL_ONLINE_SIGN_IN, NULL, 0U);
			return;
		}

		/* The password is named by one serial from the first time it is given. */
		if (token->serial == 0U)
			token->serial = ac_store_next_serial(store);

		/* Password re-verification on refusal is not implemented yet. */
		if (rejected == token->serial) {
			op_send_end(connection, request, KL_ONLINE_OFFLINE, NULL, 0U);
			return;
		}

		/* The password, with the name to use it with. */
		op_send_secret(connection, request, account->secret, strlen(account->secret), account->user, token->serial, 0U);
		return;
	}

	/* An OAuth account without a refresh token cannot be renewed. */
	if (account->secret[0] == '\0') {
		op_send_end(connection, request, KL_ONLINE_SIGN_IN, NULL, 0U);
		return;
	}

	/* Samples both clocks for expiry, rejection-cooldown and failure-hold checks. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	real_now = time(NULL);

	/*
	 * Handles a cached access token: an older serial or no rejection uses it
	 * while more than AC_TOKEN_MARGIN seconds remain; rejecting a token that
	 * was itself just renewed within five minutes returns SERVER (300s)
	 * without changing the account's state.
	 */
	for_rejected = 0;
	if (token->value != NULL) {
		if (rejected != 0U && rejected == token->serial) {
			recent = ac_token_refused_recently_at(token, &now);
			if (recent != 0) {
				op_send_end(connection, request, KL_ONLINE_SERVER, NULL, AC_REJECT_HOLD);
				return;
			}

			/* Drops the rejected token bytes so concurrent callers wait on the renewal. */
			ac_token_clear(token);
			for_rejected = 1;
		} else {
			left = ac_token_left_at(token, &now, real_now);
			if (left > AC_TOKEN_MARGIN) {
				op_send_secret(connection, request, token->value, token->length, NULL, token->serial, (uint32_t)left);
				return;
			}
		}
	}

	/* Repeats an active OFFLINE (5s) or SERVER (retry_after) hold without calling the service. */
	retry_after = 0U;
	held = ac_hold_active_at(hold, &now, &retry_after);
	if (held != 0) {
		if (hold->result == KL_ONLINE_SERVER)
			op_send_end(connection, request, hold->result, hold->detail[0] != '\0' ? hold->detail : NULL, retry_after);
		else
			op_send_end(connection, request, hold->result, NULL, 0U);
		return;
	}
	hold->result = 0U;

	/* Starts or coalesces onto the single refresh job for this account. */
	ac_refresh_request(store, connection, request, live, index, use, rejected, for_rejected);
}

/*
 * Sends an ACP_OP_END answer with optional detail and retry_after (1..600).
 */
void
op_send_end(
	struct ac_connection *connection,
	uint32_t request,
	uint32_t result,
	const char *detail,
	uint32_t retry_after)
{
	struct acp_writer writer;

	/* Builds the END frame with the optional diagnostic items allowed by the protocol. */
	acp_begin(&writer, answer_frame, sizeof(answer_frame), ACP_OP_END, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, result);
	if (detail != NULL && detail[0] != '\0')
		acp_put_text(&writer, ACP_TAG_DETAIL, detail);
	if (retry_after >= ACP_RETRY_AFTER_MIN && retry_after <= ACP_RETRY_AFTER_MAX)
		acp_put_u32(&writer, ACP_TAG_RETRY_AFTER, retry_after);
	send_answer(connection, &writer);
}

/*
 * Sends an ACP_OP_SECRET answer carrying an access token (user == NULL) or
 * an Apple app password (user != NULL).
 */
void
op_send_secret(
	struct ac_connection *connection,
	uint32_t request,
	const char *secret,
	size_t length,
	const char *user,
	uint64_t serial,
	uint32_t valid)
{
	struct acp_writer writer;
	uint32_t password;

	/* Only a password comes with the name to use it with. */
	password = 0U;
	if (user != NULL)
		password = 1U;

	/* The SECRET of the request. */
	acp_begin(&writer, answer_frame, sizeof(answer_frame), ACP_OP_SECRET, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, KL_ONLINE_OK);
	acp_put_bytes(&writer, ACP_TAG_SECRET, secret, length);
	acp_put_u32(&writer, ACP_TAG_PASSWORD, password);
	acp_put_u64(&writer, ACP_TAG_SERIAL, serial);
	acp_put_u32(&writer, ACP_TAG_VALID, valid);
	if (user != NULL)
		acp_put_text(&writer, ACP_TAG_USER, user);
	send_answer(connection, &writer);
}

/* Answers the user's accounts, those used for any of the asked uses (0: all). */
static void
run_list(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const void *body,
	size_t length)
{
	const struct ac_account *account;
	struct ac_live *live;
	struct acp_writer writer;
	uint32_t uses;
	size_t i;
	int error;

	/* The uses asked for. */
	uses = item_number(body, length, ACP_TAG_USES);

	/* The list to come tells of the state as it is now, so no CHANGED of it is due. */
	connection->listed = 0;
	error = ac_live_get(store, connection->uid, &live);
	connection->listed = 1;
	connection->told = 0;
	if (error != 0) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* The answer, without any service that can be added: signing in is not done yet. */
	acp_begin(&writer, answer_frame, sizeof(answer_frame), ACP_OP_ACCOUNTS, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, KL_ONLINE_OK);
	acp_put_u32(&writer, ACP_TAG_SERVICES, 0);
	for (i = 0; i < live->user.account_count; i++) {
		account = &live->user.accounts[i];
		if (uses != 0 && (account->uses & uses) == 0)
			continue;
		put_account(&writer, account);
	}
	send_answer(connection, &writer);
}

/* Decodes a TOKEN request and hands it to op_token_serve. */
static void
run_token(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const void *body,
	size_t length)
{
	char id[ACP_ID_LEN + 1U];
	uint64_t rejected;
	uint32_t use;
	int error;

	/* What is asked: the account, the use and the token the service refused. */
	error = item_text(body, length, ACP_TAG_ID, id, sizeof(id));
	if (error != 0) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	use = item_number(body, length, ACP_TAG_USES);
	rejected = item_wide(body, length, ACP_TAG_SERIAL);

	/* Serves from cache or starts/joins a refresh job. */
	op_token_serve(store, connection, request, id, use, rejected);
}

/* Ends a waiting request as cancelled; a number nothing waits under is ignored. */
static void
run_cancel(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request)
{
	int waited;

	/* Detaches the request from any refresh job so it will not be answered twice. */
	ac_refresh_cancel_request(store, connection, request);

	/* A cancel has no answer of its own: the request it names ends. */
	waited = ac_connection_done(connection, request);
	if (waited)
		op_send_end(connection, request, KL_ONLINE_CANCELLED, NULL, 0U);
}

/* Keeps a named secret in the user's file. */
static void
run_secret_save(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const void *body,
	size_t length)
{
	struct acp_item secret;
	struct ac_live *live;
	char label[ACP_LABEL_MAX + 1U];
	uid_t uid;
	int found;
	int error;

	/* The label and the bytes. */
	uid = connection->uid;
	error = item_text(body, length, ACP_TAG_LABEL, label, sizeof(label));
	found = find_item(body, length, ACP_TAG_SECRET, &secret);
	if (error != 0 || !found) {
		send_secret_end(connection, request, ACP_ERR_EINVAL);
		return;
	}

	/* The user's state, then the secret in it and on the disk. */
	error = ac_live_get(store, uid, &live);
	if (error != 0) {
		send_secret_end(connection, request, ACP_ERR_EIO);
		return;
	}
	error = ac_secret_put(&live->user, label, secret.data, secret.length);
	if (error != 0) {
		send_secret_end(connection, request, protocol_error(error));
		return;
	}
	error = ac_live_save(store, live, 1);

	/* A state the file does not hold is read again rather than trusted. */
	if (error != 0 && error != ESTALE)
		ac_live_drop(store, uid);
	send_secret_end(connection, request, protocol_error(error));
}

/* Gives a named secret of the user. */
static void
run_secret_load(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const void *body,
	size_t length)
{
	const struct ac_secret *secret;
	struct acp_writer writer;
	struct ac_live *live;
	char label[ACP_LABEL_MAX + 1U];
	int error;

	/* The label asked for. */
	error = item_text(body, length, ACP_TAG_LABEL, label, sizeof(label));
	if (error != 0) {
		send_secret_end(connection, request, ACP_ERR_EINVAL);
		return;
	}

	/* The secret of that label. */
	error = ac_live_get(store, connection->uid, &live);
	if (error != 0) {
		send_secret_end(connection, request, ACP_ERR_EIO);
		return;
	}
	secret = ac_secret_find(&live->user, label);
	if (secret == NULL) {
		send_secret_end(connection, request, ACP_ERR_ENOENT);
		return;
	}

	/* The answer carries it. */
	acp_begin(&writer, answer_frame, sizeof(answer_frame), ACP_OP_SECRET, request);
	acp_put_u32(&writer, ACP_TAG_ERRNO, ACP_ERR_OK);
	acp_put_bytes(&writer, ACP_TAG_SECRET, secret->data, secret->size);
	send_answer(connection, &writer);
}

/* Removes a named secret from the user's file. */
static void
run_secret_erase(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const void *body,
	size_t length)
{
	struct ac_live *live;
	char label[ACP_LABEL_MAX + 1U];
	uid_t uid;
	int error;

	/* The label to remove. */
	uid = connection->uid;
	error = item_text(body, length, ACP_TAG_LABEL, label, sizeof(label));
	if (error != 0) {
		send_secret_end(connection, request, ACP_ERR_EINVAL);
		return;
	}

	/* Out of the state, then out of the file. */
	error = ac_live_get(store, uid, &live);
	if (error != 0) {
		send_secret_end(connection, request, ACP_ERR_EIO);
		return;
	}
	error = ac_secret_remove(&live->user, label);
	if (error != 0) {
		send_secret_end(connection, request, protocol_error(error));
		return;
	}
	error = ac_live_save(store, live, 0);

	/* A state the file does not hold is read again rather than trusted. */
	if (error != 0 && error != ESTALE)
		ac_live_drop(store, uid);
	send_secret_end(connection, request, protocol_error(error));
}

/* Puts one account of a list: what names it and what it is used for, never its secret. */
static void
put_account(
	struct acp_writer *writer,
	const struct ac_account *account)
{
	uint32_t offered;
	uint32_t state;

	/* A service with a password has no storage. */
	offered = AC_OFFERED_ALL;
	if (account->service == KL_ONLINE_SERVICE_APPLE)
		offered = AC_OFFERED_APPLE;

	/* An account that is not in order has to sign in again. */
	state = KL_ONLINE_OK;
	if (account->state != KL_ONLINE_OK)
		state = KL_ONLINE_SIGN_IN;

	/* The items of the account. */
	acp_nest(writer, ACP_TAG_ACCOUNT);
	acp_put_text(writer, ACP_TAG_ID, account->id);
	acp_put_u32(writer, ACP_TAG_SERVICE, account->service);
	acp_put_u32(writer, ACP_TAG_USES, account->uses);
	acp_put_u32(writer, ACP_TAG_OFFERED, offered);
	acp_put_u32(writer, ACP_TAG_STATE, state);
	acp_put_text(writer, ACP_TAG_ADDRESS, account->address);
	acp_put_text(writer, ACP_TAG_NAME, account->name);
	acp_put_u64(writer, ACP_TAG_USED, (uint64_t)account->used);
	acp_nest_end(writer);
}

/* Finishes an answer, sends it and wipes the room it was put together in. */
static void
send_answer(
	struct ac_connection *connection,
	struct acp_writer *writer)
{
	size_t length;

	/* An answer that did not fit cannot be given: the client is closed. */
	length = acp_end(writer);
	if (length == 0)
		connection->broken = 1;
	else
		ac_connection_send(connection, answer_frame, length);
	pk_crypto_wipe(answer_frame, writer->length);
}

/* Ends a request for a named secret with the protocol's error number. */
static void
send_secret_end(
	struct ac_connection *connection,
	uint32_t request,
	uint32_t number)
{
	struct acp_writer writer;
	uint32_t result;

	/* The result is OK only without an error. */
	result = KL_ONLINE_OK;
	if (number != ACP_ERR_OK)
		result = KL_ONLINE_FAILED;

	/* The END of the request. */
	acp_begin(&writer, answer_frame, sizeof(answer_frame), ACP_OP_END, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, result);
	acp_put_u32(&writer, ACP_TAG_ERRNO, number);
	send_answer(connection, &writer);
}

/* The protocol's number of an errno value of the state or the file. */
static uint32_t
protocol_error(
	int error)
{
	/* The errors the protocol names; any other is a failure to read or write. */
	switch (error) {
	case 0:
		return ACP_ERR_OK;
	case ENOENT:
		return ACP_ERR_ENOENT;
	case ENOSPC:
		return ACP_ERR_ENOSPC;
	case EINVAL:
		return ACP_ERR_EINVAL;
	default:
		return ACP_ERR_EIO;
	}
}

/* The item of a tag in a checked body: 1 with the item, or 0. */
static int
find_item(
	const void *body,
	size_t length,
	uint16_t tag,
	struct acp_item *item)
{
	struct acp_reader reader;
	int found;

	/* Walks the items. */
	acp_read(&reader, body, length);
	for (;;) {
		found = acp_next(&reader, item);
		if (found != 1)
			return 0;
		if (item->tag == tag)
			return 1;
	}
}

/* The number of an item, or 0 when there is none. */
static uint32_t
item_number(
	const void *body,
	size_t length,
	uint16_t tag)
{
	struct acp_item item;
	uint32_t number;
	int found;
	int error;

	/* The item, then its number. */
	found = find_item(body, length, tag, &item);
	if (!found)
		return 0;
	error = acp_u32(&item, &number);
	if (error != 0)
		return 0;

	/* Succeeded: the number. */
	return number;
}

/* The 64-bit number of an item, or 0 when there is none. */
static uint64_t
item_wide(
	const void *body,
	size_t length,
	uint16_t tag)
{
	struct acp_item item;
	uint64_t number;
	int found;
	int error;

	/* The item, then its number. */
	found = find_item(body, length, tag, &item);
	if (!found)
		return 0;
	error = acp_u64(&item, &number);
	if (error != 0)
		return 0;

	/* Succeeded: the number. */
	return number;
}

/* Copies the text of an item: 0, or EPROTO when there is none or it is not text that fits. */
static int
item_text(
	const void *body,
	size_t length,
	uint16_t tag,
	char *text,
	size_t size)
{
	struct acp_item item;
	int found;
	int error;

	/* The item, then its text. */
	found = find_item(body, length, tag, &item);
	if (!found)
		return EPROTO;
	error = acp_text(&item, text, size);
	if (error != 0)
		return error;

	/* Succeeded: the text is copied. */
	return 0;
}

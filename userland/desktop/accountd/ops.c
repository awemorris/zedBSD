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
 * no request can name another user.  A list and a token are answered from the
 * state; a named secret is saved, given or erased in the user's file.  Signing
 * in, changing an account's uses and removing an account are not done yet, and
 * renewing a token answers that the service cannot be reached.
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

/* A token with less than this left is renewed before it is given out. */
#define AC_TOKEN_MARGIN		300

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
static void run_cancel(struct ac_connection *connection, uint32_t request);
static void run_secret_save(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static void run_secret_load(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static void run_secret_erase(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static uint32_t ac_refresh_start(struct ac_store *store, struct ac_live *live, size_t index);
static void refresh(struct ac_store *store, struct ac_connection *connection, uint32_t request, struct ac_live *live, size_t index);
static void put_account(struct acp_writer *writer, const struct ac_account *account);
static void send_answer(struct ac_connection *connection, struct acp_writer *writer);
static void send_end(struct ac_connection *connection, uint32_t request, uint32_t result);
static void send_secret_end(struct ac_connection *connection, uint32_t request, uint32_t number);
static void send_secret(struct ac_connection *connection, uint32_t request, const char *secret, size_t length, const char *user, uint64_t serial, uint32_t valid);
static uint32_t protocol_error(int error);
static int find_item(const void *body, size_t length, uint16_t tag, struct acp_item *item);
static uint32_t item_number(const void *body, size_t length, uint16_t tag);
static uint64_t item_wide(const void *body, size_t length, uint16_t tag);
static int item_text(const void *body, size_t length, uint16_t tag, char *text, size_t size);
static uint64_t next_serial(struct ac_store *store);
static long token_left(const struct ac_token *token);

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
		run_cancel(connection, header->request);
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
		send_end(connection, header->request, KL_ONLINE_FAILED);
		break;
	}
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
		send_end(connection, request, KL_ONLINE_FAILED);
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

/* Answers a token, or the password, of one account for one use. */
static void
run_token(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const void *body,
	size_t length)
{
	const struct ac_account *account;
	struct ac_token *token;
	struct ac_live *live;
	char id[ACP_ID_LEN + 1U];
	uint64_t rejected;
	uint32_t use;
	size_t index;
	long left;
	int error;

	/* What is asked: the account, the use and the token the service refused. */
	error = item_text(body, length, ACP_TAG_ID, id, sizeof(id));
	if (error != 0) {
		send_end(connection, request, KL_ONLINE_FAILED);
		return;
	}
	use = item_number(body, length, ACP_TAG_USES);
	rejected = item_wide(body, length, ACP_TAG_SERIAL);

	/* The account, among the user's own. */
	error = ac_live_get(store, connection->uid, &live);
	if (error != 0) {
		send_end(connection, request, KL_ONLINE_FAILED);
		return;
	}
	account = ac_account_find(&live->user, id);
	if (account == NULL) {
		send_end(connection, request, KL_ONLINE_GONE);
		return;
	}

	/* The user's choice of uses, then the account's state. */
	if ((account->uses & use) == 0) {
		send_end(connection, request, KL_ONLINE_USE_OFF);
		return;
	}

	/* An account that is not in order gives nothing until the user signs in again. */
	if (account->state != KL_ONLINE_OK) {
		send_end(connection, request, KL_ONLINE_SIGN_IN);
		return;
	}
	index = (size_t)(account - live->user.accounts);
	token = &live->tokens[index];

	/* A service with a password gives the one it keeps, unless that very one was refused. */
	if (account->service == KL_ONLINE_SERVICE_APPLE) {
		/* Without a password kept, only signing in again gives one. */
		if (account->secret[0] == '\0') {
			send_end(connection, request, KL_ONLINE_SIGN_IN);
			return;
		}

		/* The password is named by one serial from the first time it is given. */
		if (token->serial == 0)
			token->serial = next_serial(store);

		/* The one refused is checked again with the service before it is given. */
		if (rejected == token->serial) {
			refresh(store, connection, request, live, index);
			return;
		}

		/* The password, with the name to use it with. */
		send_secret(connection, request, account->secret, strlen(account->secret), account->user, token->serial, 0);
		return;
	}

	/* The token held, while it has long enough left and was not the one refused. */
	if (token->value != NULL && rejected != token->serial) {
		left = token_left(token);
		if (left > AC_TOKEN_MARGIN) {
			send_secret(connection, request, token->value, token->length, NULL, token->serial, (uint32_t)left);
			return;
		}
	}
	refresh(store, connection, request, live, index);
}

/* Ends a waiting request as cancelled; a number nothing waits under is ignored. */
static void
run_cancel(
	struct ac_connection *connection,
	uint32_t request)
{
	int waited;

	/* A cancel has no answer of its own: the request it names ends. */
	waited = ac_connection_done(connection, request);
	if (waited)
		send_end(connection, request, KL_ONLINE_CANCELLED);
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

/*
 * Starts renewing the token of an account, and gives how the request ends
 * now.  Nothing speaks to a service yet, so it cannot be reached.
 */
static uint32_t
ac_refresh_start(
	struct ac_store *store,
	struct ac_live *live,
	size_t index)
{
	(void)store;
	(void)live;
	(void)index;

	/* Succeeded: the answer is that the service is out of reach. */
	return KL_ONLINE_OFFLINE;
}

/* Waits for a renewal of the account's token, within the waiting requests one client may have. */
static void
refresh(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	struct ac_live *live,
	size_t index)
{
	uint32_t result;
	int error;

	/* A client with too many waiting is told so at once. */
	error = ac_connection_wait(connection, request);
	if (error != 0) {
		send_end(connection, request, KL_ONLINE_FAILED);
		return;
	}

	/* The renewal ends at once, and the request with it. */
	result = ac_refresh_start(store, live, index);
	(void)ac_connection_done(connection, request);
	send_end(connection, request, result);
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

/* Ends a request with a result. */
static void
send_end(
	struct ac_connection *connection,
	uint32_t request,
	uint32_t result)
{
	struct acp_writer writer;

	/* The END of the request. */
	acp_begin(&writer, answer_frame, sizeof(answer_frame), ACP_OP_END, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, result);
	send_answer(connection, &writer);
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

/* Answers a token, or with a user a password. */
static void
send_secret(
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
	password = 0;
	if (user != NULL)
		password = 1;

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

/* The next serial of a token, never 0. */
static uint64_t
next_serial(
	struct ac_store *store)
{
	/* Counts on from the random start, passing over 0. */
	store->serial++;
	if (store->serial == 0)
		store->serial++;

	/* Succeeded: the serial. */
	return store->serial;
}

/* The whole seconds a token still has by both clocks, the sooner end counting. */
static long
token_left(
	const struct ac_token *token)
{
	struct timespec now;
	long steady;
	long calendar;
	int status;

	/* A clock that cannot be read leaves the token no time. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return 0;

	/* What is left on the monotonic clock, a started second not counted. */
	steady = (long)(token->good.tv_sec - now.tv_sec);
	if (now.tv_nsec > token->good.tv_nsec)
		steady--;

	/* What is left by the calendar, which moves on while the machine sleeps. */
	calendar = (long)(token->good_real - time(NULL));

	/* Succeeded: the sooner of the two. */
	if (calendar < steady)
		steady = calendar;
	if (steady < 0)
		steady = 0;
	return steady;
}

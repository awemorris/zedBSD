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
 * background refresh job (refresh.c); an Apple password sign-in or rejected
 * password re-check runs in a network worker; uses changes and removals update
 * the user's file atomically; and a named secret is saved, given or erased in
 * the user's file.
 *
 * Answers are put together in one buffer, which is wiped after each, since
 * they may carry secrets.
 */

#include "ops.h"
#include "provider.h"
#include "state.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <stdlib.h>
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
static void run_sign_in(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static void run_sign_in_apple(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static void run_sign_in_page(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static uint32_t services_available(void);
static void run_cancel(struct ac_store *store, struct ac_connection *connection, uint32_t request);
static void run_set_uses(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static void run_remove(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static void run_secret_save(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static void run_secret_load(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static void run_secret_erase(struct ac_store *store, struct ac_connection *connection, uint32_t request, const void *body, size_t length);
static int ascii_lower(int ch);
static int valid_apple_address(const char *address);
static int valid_apple_password(const unsigned char *bytes, size_t length);
static void lowercase_copy(const char *source, char *dest, size_t size);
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
	case ACP_OP_SIGN_IN:
		run_sign_in(store, connection, header->request, body, length);
		break;
	case ACP_OP_CANCEL:
		run_cancel(store, connection, header->request);
		break;
	case ACP_OP_SET_USES:
		run_set_uses(store, connection, header->request, body, length);
		break;
	case ACP_OP_REMOVE:
		run_remove(store, connection, header->request, body, length);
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
		/* Operations this version does not know. */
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

		/* A refusal of the current serial re-verifies the password against IMAP (at most once per 5 minutes). */
		if (rejected != 0U && rejected == token->serial) {
			status = clock_gettime(CLOCK_MONOTONIC, &now);
			if (status != 0) {
				op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
				return;
			}
			recent = ac_token_checked_recently_at(token, &now);
			if (recent != 0) {
				op_send_end(connection, request, KL_ONLINE_SERVER, NULL, AC_REJECT_HOLD);
				return;
			}
			retry_after = 0U;
			held = ac_hold_active_at(hold, &now, &retry_after);
			if (held != 0) {
				if (hold->result == KL_ONLINE_SERVER)
					op_send_end(connection, request, hold->result, NULL, retry_after);
				else
					op_send_end(connection, request, hold->result, NULL, 0U);
				return;
			}
			hold->result = 0U;
			ac_apple_check_request(store, connection, request, live, index, use, rejected);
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
 * Sends an ACP_OP_END answer carrying a completed sign-in's account identifier.
 */
void
op_send_end_id(
	struct ac_connection *connection,
	uint32_t request,
	uint32_t result,
	const char *id)
{
	struct acp_writer writer;

	/* Builds the END frame with the account identifier when provided. */
	acp_begin(&writer, answer_frame, sizeof(answer_frame), ACP_OP_END, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, result);
	if (id != NULL && id[0] != '\0')
		acp_put_text(&writer, ACP_TAG_ID, id);
	send_answer(connection, &writer);
}

/*
 * Sends an ACP_OP_OPEN with the page a sign-in is done on; the request keeps
 * waiting for its END.
 */
void
op_send_open(
	struct ac_connection *connection,
	uint32_t request,
	const char *url,
	const char *admin_url)
{
	struct acp_writer writer;

	/* The page, and the administrator's page when the service has one. */
	acp_begin(&writer, answer_frame, sizeof(answer_frame), ACP_OP_OPEN, request);
	acp_put_text(&writer, ACP_TAG_URL, url);
	if (admin_url != NULL && admin_url[0] != '\0')
		acp_put_text(&writer, ACP_TAG_ADMIN_URL, admin_url);
	send_answer(connection, &writer);
}

/*
 * Sends the END of a sign-in that an administrator has to approve.
 */
void
op_send_end_admin(
	struct ac_connection *connection,
	uint32_t request,
	const char *detail,
	const char *admin_url)
{
	struct acp_writer writer;

	/* The result, what the service said, and where it is approved. */
	acp_begin(&writer, answer_frame, sizeof(answer_frame), ACP_OP_END, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, KL_ONLINE_ADMIN);
	if (detail != NULL && detail[0] != '\0')
		acp_put_text(&writer, ACP_TAG_DETAIL, detail);
	if (admin_url != NULL && admin_url[0] != '\0')
		acp_put_text(&writer, ACP_TAG_ADMIN_URL, admin_url);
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
	uint32_t services;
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

	/* The services that can be added now, then the accounts. */
	services = services_available();
	acp_begin(&writer, answer_frame, sizeof(answer_frame), ACP_OP_ACCOUNTS, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, KL_ONLINE_OK);
	acp_put_u32(&writer, ACP_TAG_SERVICES, services);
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

/* Starts a sign-in: Apple's by password, another service's on its page. */
static void
run_sign_in(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const void *body,
	size_t length)
{
	uint32_t service;

	/* Apple has no page to sign in on. */
	service = item_number(body, length, ACP_TAG_SERVICE);
	if (service == KL_ONLINE_SERVICE_APPLE)
		run_sign_in_apple(store, connection, request, body, length);
	else
		run_sign_in_page(store, connection, request, body, length);
}

/* Starts a sign-in on a service's page, after the checks that need no page. */
static void
run_sign_in_page(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const void *body,
	size_t length)
{
	const struct ac_provider *provider;
	const struct ac_account *existing;
	const char *target;
	struct ac_client client;
	struct ac_live *live;
	char target_id[ACP_ID_LEN + 1U];
	char page[ACP_PAGE_MAX + 1U];
	uint32_t service;
	uint32_t uses;
	int error;

	/* The service has to be one this system can sign in to. */
	service = item_number(body, length, ACP_TAG_SERVICE);
	uses = item_number(body, length, ACP_TAG_USES);
	provider = ac_provider_find(service);
	error = ENOENT;
	if (provider != NULL)
		error = ac_client_read(ac_providers_path(), service, &client);
	pk_crypto_wipe(&client, sizeof(client));
	if (error != 0) {
		op_send_end(connection, request, KL_ONLINE_NOT_SET_UP, NULL, 0U);
		return;
	}

	/* Loads the user's current account state. */
	error = ac_live_get(store, connection->uid, &live);
	if (error != 0) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* An account signed in again has to be there and of the service; a new one needs room. */
	target = NULL;
	error = item_text(body, length, ACP_TAG_ID, target_id, sizeof(target_id));
	if (error == 0 && target_id[0] != '\0')
		target = target_id;
	if (target != NULL) {
		existing = ac_account_find(&live->user, target);
		if (existing == NULL) {
			op_send_end(connection, request, KL_ONLINE_GONE, NULL, 0U);
			return;
		}
		if (existing->service != service) {
			op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
			return;
		}
	} else if (live->user.account_count >= AC_ACCOUNTS_MAX) {
		op_send_end(connection, request, KL_ONLINE_FULL, NULL, 0U);
		return;
	}

	/* The words of the browser's last page, when the client gives any. */
	error = item_text(body, length, ACP_TAG_PAGE, page, sizeof(page));
	if (error != 0)
		page[0] = '\0';
	ac_page_sign_in_request(store, connection, request, target, service, uses, page);
}

/* The services a user can add now: Apple, and each whose client identifier is set. */
static uint32_t
services_available(void)
{
	struct ac_client client;
	uint32_t services;
	unsigned i;
	int error;

	/* Apple needs no client identifier. */
	services = 1U << KL_ONLINE_SERVICE_APPLE;

	/* The services of the table that the setting file has an identifier for. */
	for (i = 0U; i < ac_provider_count; i++) {
		error = ac_client_read(ac_providers_path(), ac_providers[i].service, &client);
		pk_crypto_wipe(&client, sizeof(client));
		if (error == 0)
			services |= 1U << ac_providers[i].service;
	}

	/* Succeeded: the bits of the services. */
	return services;
}

/* Starts adding or re-signing-in an Apple account with an app-specific password. */
static void
run_sign_in_apple(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const void *body,
	size_t length)
{
	const struct ac_account *existing;
	struct ac_live *live;
	struct acp_item secret_item;
	char target_id[ACP_ID_LEN + 1U];
	char address[ACP_ADDRESS_MAX + 1U];
	char subject[ACP_SUBJECT_MAX + 1U];
	char *password;
	uint32_t uses;
	int has_id;
	int has_address;
	int found_secret;
	int valid_addr;
	int valid_pass;
	int differs;
	int error;

	/* Decodes the desired uses. */
	uses = item_number(body, length, ACP_TAG_USES);

	/* Apple accounts only offer mail and calendar; refuse storage. */
	if ((uses & ~AC_OFFERED_APPLE) != 0U) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Loads the user's current account state. */
	error = ac_live_get(store, connection->uid, &live);
	if (error != 0) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Validates the password bytes locally so control bytes or UTF-8 never reach IMAP. */
	found_secret = find_item(body, length, ACP_TAG_SECRET, &secret_item);
	if (found_secret == 0) {
		op_send_end(connection, request, KL_ONLINE_BAD_PASSWORD, NULL, 0U);
		return;
	}
	valid_pass = valid_apple_password(secret_item.data, secret_item.length);
	if (valid_pass == 0) {
		op_send_end(connection, request, KL_ONLINE_BAD_PASSWORD, NULL, 0U);
		return;
	}

	/* Extracts optional existing account id and address. */
	has_id = 0;
	target_id[0] = '\0';
	error = item_text(body, length, ACP_TAG_ID, target_id, sizeof(target_id));
	if (error == 0)
		has_id = 1;
	has_address = 0;
	address[0] = '\0';
	error = item_text(body, length, ACP_TAG_ADDRESS, address, sizeof(address));
	if (error == 0 && address[0] != '\0')
		has_address = 1;

	/* Checks re-sign-in target or capacity for a new account before contacting IMAP. */
	if (has_id != 0) {
		existing = ac_account_find(&live->user, target_id);
		if (existing == NULL) {
			op_send_end(connection, request, KL_ONLINE_GONE, NULL, 0U);
			return;
		}
		if (existing->service != KL_ONLINE_SERVICE_APPLE) {
			op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
			return;
		}
		if (has_address == 0)
			memcpy(address, existing->address, sizeof(address));
		valid_addr = valid_apple_address(address);
		if (valid_addr == 0) {
			op_send_end(connection, request, KL_ONLINE_BAD_PASSWORD, NULL, 0U);
			return;
		}
		lowercase_copy(address, subject, sizeof(subject));
		if (existing->subject[0] != '\0') {
			differs = strcmp(existing->subject, subject);
			if (differs != 0) {
				op_send_end(connection, request, KL_ONLINE_OTHER_ACCOUNT, NULL, 0U);
				return;
			}
		}
	} else {
		if (has_address == 0) {
			op_send_end(connection, request, KL_ONLINE_BAD_PASSWORD, NULL, 0U);
			return;
		}
		valid_addr = valid_apple_address(address);
		if (valid_addr == 0) {
			op_send_end(connection, request, KL_ONLINE_BAD_PASSWORD, NULL, 0U);
			return;
		}
		lowercase_copy(address, subject, sizeof(subject));
		existing = ac_account_match(&live->user, KL_ONLINE_SERVICE_APPLE, subject);
		if (existing == NULL && live->user.account_count >= AC_ACCOUNTS_MAX) {
			op_send_end(connection, request, KL_ONLINE_FULL, NULL, 0U);
			return;
		}
	}

	/* Copies the validated password into a NUL-terminated buffer for the job scheduler and wipes it. */
	password = malloc(secret_item.length + 1U);
	if (password == NULL) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	memcpy(password, secret_item.data, secret_item.length);
	password[secret_item.length] = '\0';

	ac_apple_sign_in_request(store,
				 connection,
				 request,
				 has_id != 0 ? target_id : NULL,
				 uses,
				 address,
				 subject,
				 password);
	pk_crypto_wipe(password, secret_item.length + 1U);
	free(password);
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

/* Changes the enabled uses of an account, preserving its cached token when scopes suffice. */
static void
run_set_uses(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const void *body,
	size_t length)
{
	const struct ac_provider *provider;
	struct ac_account *account;
	struct ac_live *live;
	char id[ACP_ID_LEN + 1U];
	uint32_t uses;
	uint32_t old_uses;
	uint32_t offered;
	uint32_t added;
	uint32_t covered;
	int error;

	/* Decodes the target account id and desired uses bitmask. */
	error = item_text(body, length, ACP_TAG_ID, id, sizeof(id));
	if (error != 0) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	uses = item_number(body, length, ACP_TAG_USES);

	/* Looks up the user's account. */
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

	/* Refuses any use bit that the service does not offer. */
	offered = AC_OFFERED_ALL;
	if (account->service == KL_ONLINE_SERVICE_APPLE)
		offered = AC_OFFERED_APPLE;
	if ((uses & ~offered) != 0U) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Adding a use requires granted scopes to cover every desired use; otherwise ask to sign in again. */
	added = uses & ~account->uses;
	if (added != 0U) {
		if (account->service == KL_ONLINE_SERVICE_APPLE) {
			covered = AC_OFFERED_APPLE;
		} else {
			provider = ac_provider_find(account->service);
			if (provider == NULL) {
				op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
				return;
			}
			covered = ac_uses_of_scopes(provider, account->scopes);
		}
		if ((uses & ~covered) != 0U) {
			op_send_end(connection, request, KL_ONLINE_SIGN_IN, NULL, 0U);
			return;
		}
	}

	/* Leaves the file and version alone when the uses bitmask is unchanged. */
	if (uses == account->uses) {
		op_send_end(connection, request, KL_ONLINE_OK, NULL, 0U);
		return;
	}

	/* Saves the updated uses atomically; restores memory if the write fails. */
	old_uses = account->uses;
	account->uses = uses;
	error = ac_live_save(store, live, 0);
	if (error == ESTALE) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}
	if (error != 0) {
		account->uses = old_uses;
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Bumps version so stale in-flight refreshes discard their results, keeping cached token intact. */
	account->version++;
	ac_changed(store, connection->uid);
	op_send_end(connection, request, KL_ONLINE_OK, NULL, 0U);
}

/* Removes an account, wipes its cache and secret, cancels in-flight jobs and notifies clients. */
static void
run_remove(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const void *body,
	size_t length)
{
	struct ac_account *account;
	struct ac_live *live;
	char id[ACP_ID_LEN + 1U];
	size_t index;
	int error;

	/* Decodes the target account identifier. */
	error = item_text(body, length, ACP_TAG_ID, id, sizeof(id));
	if (error != 0) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Finds the account among the user's own. */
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

	/* Saves the removal atomically first; if saving fails, memory and running jobs stay intact. */
	index = (size_t)(account - live->user.accounts);
	error = ac_live_remove_account(store, live, index);
	if (error != 0) {
		op_send_end(connection, request, KL_ONLINE_FAILED, NULL, 0U);
		return;
	}

	/* Closes in-flight jobs for the removed account, answers waiters with GONE, and broadcasts CHANGED. */
	ac_refresh_remove_account(store, connection->uid, id);
	ac_changed(store, connection->uid);
	op_send_end(connection, request, KL_ONLINE_OK, NULL, 0U);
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

/* Lowercases one ASCII letter without depending on locale. */
static int
ascii_lower(
	int ch)
{
	/* Maps 'A'..'Z' to 'a'..'z'. */
	if (ch >= 'A' && ch <= 'Z')
		return ch + ('a' - 'A');

	/* Leaves other bytes unchanged. */
	return ch;
}

/* Checks that an Apple address is printable non-space ASCII with one interior '@'. */
static int
valid_apple_address(
	const char *address)
{
	size_t length;
	size_t index;
	size_t at_pos;
	int at_count;
	unsigned char byte;

	/* Enforces non-empty length within protocol limits. */
	length = strnlen(address, ACP_ADDRESS_MAX + 1U);
	if (length == 0U || length > ACP_ADDRESS_MAX)
		return 0;

	/* Accepts printable non-space ASCII only and requires one interior '@'. */
	at_count = 0;
	at_pos = 0U;
	for (index = 0U; index < length; index++) {
		byte = (unsigned char)address[index];
		if (byte <= 0x20U || byte >= 0x7fU)
			return 0;
		if (byte == '@') {
			at_pos = index;
			at_count++;
		}
	}
	if (at_count != 1 || at_pos == 0U || at_pos + 1U >= length)
		return 0;

	/* Succeeded. */
	return 1;
}

/* Checks that raw Apple password bytes are 1..8192 printable ASCII bytes (no controls, NUL or UTF-8). */
static int
valid_apple_password(
	const unsigned char *bytes,
	size_t length)
{
	size_t index;

	/* Enforces non-empty length within named-secret bounds. */
	if (bytes == NULL || length == 0U || length > ACP_NAMED_SECRET_MAX)
		return 0;

	/* Rejects C0 controls, NUL, DEL and any non-ASCII byte. */
	for (index = 0U; index < length; index++) {
		if (bytes[index] < 0x20U || bytes[index] > 0x7eU)
			return 0;
	}

	/* Succeeded. */
	return 1;
}

/* Copies source into dest while lowercasing ASCII letters. */
static void
lowercase_copy(
	const char *source,
	char *dest,
	size_t size)
{
	size_t index;

	/* Copies up to size - 1 bytes lowercased. */
	if (size == 0U)
		return;
	for (index = 0U; index + 1U < size && source[index] != '\0'; index++)
		dest[index] = (char)ascii_lower((unsigned char)source[index]);
	dest[index] = '\0';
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

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd's network worker (worker.h).
 *
 * Each worker runs in its own short-lived process with only its job socket
 * open, reads one job frame from the store, executes that single network
 * operation (token refresh via ACP_OP_JOB_REFRESH, Apple IMAP password
 * verification via ACP_OP_JOB_PASSWORD or a sign-in via ACP_OP_JOB_SIGN_IN,
 * see signin.h), replies with one ACP_OP_JOB_RESULT frame and exits.  All
 * secret-bearing buffers are wiped before returning.
 */

#include "worker.h"
#include "apple.h"
#include "oauth.h"
#include "protocol.h"
#include "provider.h"
#include "signin.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <syslog.h>
#include <unistd.h>

#include <keiland/keiland_online_account.h>

static int read_all(int job, unsigned char *bytes, size_t length);
static int read_job_frame(int job, unsigned char *buffer, struct acp_header *header);
static int run_refresh_job(int job, uint32_t request, const void *body, size_t length);
static int run_password_job(int job, uint32_t request, const void *body, size_t length);
static int send_simple_result(int job, uint32_t request, uint32_t result);
static int send_refresh_ok(int job, uint32_t request, const struct ac_grant *grant);
static int send_refresh_failure(int job, uint32_t request, const struct ac_failure *failure);
static int send_password_ok(int job, uint32_t request, const char *user, const char *password);
static int send_password_failure(int job, uint32_t request, const struct ac_failure *failure);

/*
 * Executes one job read from the job socket and returns 0 when its result
 * frame was delivered to the store, or 1 on error or cancellation.
 */
int
ac_worker_run(
	int job)
{
	struct acp_header header;
	unsigned char *frame;
	int status;
	int error;

	/* Allocates one frame buffer for reading the incoming job. */
	frame = malloc(ACP_FRAME_MAX);
	if (frame == NULL)
		return 1;

	/* Reads and validates the job frame sent by the store. */
	error = read_job_frame(job, frame, &header);
	if (error != 0) {
		pk_crypto_wipe(frame, ACP_FRAME_MAX);
		free(frame);
		return 1;
	}

	/* Dispatches the job operation. */
	if (header.op == ACP_OP_JOB_REFRESH) {
		status = run_refresh_job(job, header.request, frame + ACP_HEADER_SIZE, header.length - ACP_HEADER_SIZE);
	} else if (header.op == ACP_OP_JOB_PASSWORD) {
		status = run_password_job(job, header.request, frame + ACP_HEADER_SIZE, header.length - ACP_HEADER_SIZE);
	} else if (header.op == ACP_OP_JOB_SIGN_IN) {
		status = ac_sign_in_run(job, header.request, frame + ACP_HEADER_SIZE, header.length - ACP_HEADER_SIZE);
	} else {
		/* An operation the worker does not know. */
		status = send_simple_result(job, header.request, KL_ONLINE_FAILED);
	}

	/* Wipes and frees the incoming job buffer. */
	pk_crypto_wipe(frame, ACP_FRAME_MAX);
	free(frame);

	/* Reports whether the result frame reached the store. */
	if (status != 0)
		return 1;

	/* Succeeded: the store has the job's result. */
	return 0;
}

/*
 * Finds one item of a checked job's body: 1 with item, 0 when it is absent.
 */
int
ac_worker_item(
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

/*
 * Sends a whole frame to the store: 0 or errno.
 */
int
ac_worker_send(
	int job,
	const unsigned char *bytes,
	size_t length)
{
	size_t done;
	ssize_t sent;

	/* As much as the socket takes each time. */
	done = 0U;
	while (done < length) {
		sent = send(job, bytes + done, length - done, MSG_NOSIGNAL);
		if (sent < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		done += (size_t)sent;
	}

	/* Succeeded: the whole frame is sent. */
	return 0;
}

/* Reads exactly length bytes from job, retrying across EINTR. */
static int
read_all(
	int job,
	unsigned char *bytes,
	size_t length)
{
	size_t done;
	ssize_t got;

	/* Loops until the whole count is read or the peer closes. */
	done = 0U;
	while (done < length) {
		got = read(job, bytes + done, length - done);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (got == 0)
			return ECONNRESET;
		done += (size_t)got;
	}

	/* Succeeded: all bytes read. */
	return 0;
}

/* Reads and validates one complete protocol frame from job into buffer. */
static int
read_job_frame(
	int job,
	unsigned char *buffer,
	struct acp_header *header)
{
	size_t body_length;
	int error;

	/* Reads and validates the 12-byte header. */
	error = read_all(job, buffer, ACP_HEADER_SIZE);
	if (error != 0)
		return error;
	error = acp_header_read(buffer, header);
	if (error != 0)
		return error;

	/* Reads the frame body and checks it against the protocol tables. */
	body_length = header->length - ACP_HEADER_SIZE;
	if (body_length > 0U) {
		error = read_all(job, buffer + ACP_HEADER_SIZE, body_length);
		if (error != 0)
			return error;
	}
	error = acp_check(header->op, buffer + ACP_HEADER_SIZE, body_length);
	if (error != 0)
		return error;

	/* Succeeded: valid job frame received. */
	return 0;
}

/* Runs one ACP_OP_JOB_REFRESH job and sends ACP_OP_JOB_RESULT back to the store. */
static int
run_refresh_job(
	int job,
	uint32_t request,
	const void *body,
	size_t length)
{
	const struct ac_provider *provider;
	struct acp_item item;
	struct ac_client client;
	struct ac_grant *grant;
	struct ac_failure *failure;
	char *refresh_token;
	char scopes[ACP_SCOPES_MAX + 1U];
	uint32_t service;
	int found;
	int error;
	int send_error;

	/* Allocates working storage for the refresh token, grant and failure off the stack. */
	refresh_token = calloc(1U, ACP_REFRESH_MAX + 1U);
	if (refresh_token == NULL) {
		send_error = send_simple_result(job, request, KL_ONLINE_FAILED);
		if (send_error != 0)
			return send_error;
		return 0;
	}
	grant = calloc(1U, sizeof(*grant));
	if (grant == NULL) {
		free(refresh_token);
		send_error = send_simple_result(job, request, KL_ONLINE_FAILED);
		if (send_error != 0)
			return send_error;
		return 0;
	}
	failure = calloc(1U, sizeof(*failure));
	if (failure == NULL) {
		free(grant);
		free(refresh_token);
		send_error = send_simple_result(job, request, KL_ONLINE_FAILED);
		if (send_error != 0)
			return send_error;
		return 0;
	}
	memset(&client, 0, sizeof(client));
	memset(scopes, 0, sizeof(scopes));

	/* Decodes the required SERVICE, REFRESH and SCOPES items from the validated job body. */
	found = ac_worker_item(body, length, ACP_TAG_SERVICE, &item);
	error = EPROTO;
	if (found != 0)
		error = acp_u32(&item, &service);
	if (error == 0) {
		found = ac_worker_item(body, length, ACP_TAG_REFRESH, &item);
		if (found == 0)
			error = EPROTO;
		else
			error = acp_text(&item, refresh_token, ACP_REFRESH_MAX + 1U);
	}
	if (error == 0) {
		found = ac_worker_item(body, length, ACP_TAG_SCOPES, &item);
		if (found == 0)
			error = EPROTO;
		else
			error = acp_text(&item, scopes, sizeof(scopes));
	}
	if (error != 0) {
		send_error = send_simple_result(job, request, KL_ONLINE_FAILED);
		goto cleanup;
	}

	/* Looks up the compiled-in provider definition and reads its client identifier. */
	provider = ac_provider_find(service);
	if (provider == NULL) {
		send_error = send_simple_result(job, request, KL_ONLINE_FAILED);
		goto cleanup;
	}
	error = ac_client_read(ac_providers_path(), service, &client);
	if (error != 0) {
		if (error == ENOENT)
			syslog(LOG_WARNING, "refresh for service %u refused: client identifier is not configured", (unsigned)service);
		else
			syslog(LOG_WARNING, "refresh for service %u refused: could not read client settings: %s", (unsigned)service, strerror(error));
		send_error = send_simple_result(job, request, KL_ONLINE_FAILED);
		goto cleanup;
	}

	/* Performs the HTTPS refresh_token exchange and sends the outcome back to the store. */
	error = ac_refresh_exchange(provider, &client, refresh_token, scopes, grant, failure);
	if (error == 0)
		send_error = send_refresh_ok(job, request, grant);
	else
		send_error = send_refresh_failure(job, request, failure);

cleanup:
	/* Wipes all secrets before returning. */
	pk_crypto_wipe(&client, sizeof(client));
	pk_crypto_wipe(refresh_token, ACP_REFRESH_MAX + 1U);
	free(refresh_token);
	pk_crypto_wipe(grant, sizeof(*grant));
	free(grant);
	pk_crypto_wipe(failure, sizeof(*failure));
	free(failure);
	pk_crypto_wipe(scopes, sizeof(scopes));

	/* Reports whether the result reached the store. */
	if (send_error != 0)
		return send_error;

	/* Succeeded. */
	return 0;
}

/* Runs one ACP_OP_JOB_PASSWORD job against Apple IMAP TLS and sends ACP_OP_JOB_RESULT back. */
static int
run_password_job(
	int job,
	uint32_t request,
	const void *body,
	size_t length)
{
	struct acp_item item;
	struct ac_failure *failure;
	char address[ACP_ADDRESS_MAX + 1U];
	char user[ACP_USER_MAX + 1U];
	char *password;
	char *accepted_password;
	const void *nul_byte;
	int found;
	int error;
	int send_error;

	/* Allocates working storage for the passwords and failure off the stack. */
	password = calloc(1U, ACP_NAMED_SECRET_MAX + 1U);
	if (password == NULL) {
		send_error = send_simple_result(job, request, KL_ONLINE_FAILED);
		if (send_error != 0)
			return send_error;
		return 0;
	}
	accepted_password = calloc(1U, ACP_NAMED_SECRET_MAX + 1U);
	if (accepted_password == NULL) {
		free(password);
		send_error = send_simple_result(job, request, KL_ONLINE_FAILED);
		if (send_error != 0)
			return send_error;
		return 0;
	}
	failure = calloc(1U, sizeof(*failure));
	if (failure == NULL) {
		free(accepted_password);
		free(password);
		send_error = send_simple_result(job, request, KL_ONLINE_FAILED);
		if (send_error != 0)
			return send_error;
		return 0;
	}
	memset(address, 0, sizeof(address));
	memset(user, 0, sizeof(user));

	/* Decodes the required ADDRESS item from the validated job body. */
	found = ac_worker_item(body, length, ACP_TAG_ADDRESS, &item);
	error = EPROTO;
	if (found != 0)
		error = acp_text(&item, address, sizeof(address));
	if (error != 0) {
		send_error = send_simple_result(job, request, KL_ONLINE_FAILED);
		goto cleanup;
	}

	/* Decodes raw SECRET bytes and rejects embedded NUL locally as BAD_PASSWORD. */
	found = ac_worker_item(body, length, ACP_TAG_SECRET, &item);
	if (found == 0 || item.length == 0U || item.length > ACP_NAMED_SECRET_MAX) {
		send_error = send_simple_result(job, request, KL_ONLINE_BAD_PASSWORD);
		goto cleanup;
	}
	nul_byte = memchr(item.data, '\0', item.length);
	if (nul_byte != NULL) {
		send_error = send_simple_result(job, request, KL_ONLINE_BAD_PASSWORD);
		goto cleanup;
	}
	memcpy(password, item.data, item.length);
	password[item.length] = '\0';

	/* Verifies the password over IMAP TLS and delivers the outcome to the store. */
	error = ac_apple_check_ex(&ac_apple_imap,
				  address,
				  password,
				  user,
				  sizeof(user),
				  accepted_password,
				  ACP_NAMED_SECRET_MAX + 1U,
				  failure);
	if (error == 0)
		send_error = send_password_ok(job, request, user, accepted_password);
	else
		send_error = send_password_failure(job, request, failure);

cleanup:
	/* Wipes every secret buffer before exiting. */
	pk_crypto_wipe(address, sizeof(address));
	pk_crypto_wipe(user, sizeof(user));
	pk_crypto_wipe(password, ACP_NAMED_SECRET_MAX + 1U);
	free(password);
	pk_crypto_wipe(accepted_password, ACP_NAMED_SECRET_MAX + 1U);
	free(accepted_password);
	pk_crypto_wipe(failure, sizeof(*failure));
	free(failure);

	/* Reports whether the result reached the store. */
	if (send_error != 0)
		return send_error;

	/* Succeeded. */
	return 0;
}

/* Sends an ACP_OP_JOB_RESULT carrying only a result code. */
static int
send_simple_result(
	int job,
	uint32_t request,
	uint32_t result)
{
	struct acp_writer writer;
	unsigned char frame[ACP_HEADER_SIZE + ACP_ITEM_HEADER_SIZE + 4U];
	size_t length;
	int error;

	/* Encodes the single-item result frame. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_JOB_RESULT, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, result);
	length = acp_end(&writer);
	if (length == 0U)
		return ENOSPC;

	/* Delivers the frame over the job socket. */
	error = ac_worker_send(job, frame, length);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Sends a successful refresh ACP_OP_JOB_RESULT carrying access token, validity and optional rotated refresh token. */
static int
send_refresh_ok(
	int job,
	uint32_t request,
	const struct ac_grant *grant)
{
	struct acp_writer writer;
	unsigned char *frame;
	size_t length;
	int error;

	/* Allocates one frame buffer so the result never overflows the stack. */
	frame = malloc(ACP_FRAME_MAX);
	if (frame == NULL)
		return ENOMEM;

	/* Encodes the access token, its lifetime and any new refresh token. */
	acp_begin(&writer, frame, ACP_FRAME_MAX, ACP_OP_JOB_RESULT, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, KL_ONLINE_OK);
	acp_put_bytes(&writer, ACP_TAG_SECRET, grant->access, strlen(grant->access));
	acp_put_u32(&writer, ACP_TAG_VALID, grant->expires);
	if (grant->refresh[0] != '\0')
		acp_put_text(&writer, ACP_TAG_REFRESH, grant->refresh);
	length = acp_end(&writer);
	if (length == 0U) {
		pk_crypto_wipe(frame, ACP_FRAME_MAX);
		free(frame);
		return ENOSPC;
	}

	/* Delivers the result and wipes the frame buffer immediately. */
	error = ac_worker_send(job, frame, length);
	pk_crypto_wipe(frame, ACP_FRAME_MAX);
	free(frame);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Sends a failed refresh ACP_OP_JOB_RESULT carrying result, detail, claims, retry_after and forget. */
static int
send_refresh_failure(
	int job,
	uint32_t request,
	const struct ac_failure *failure)
{
	struct acp_writer writer;
	unsigned char *frame;
	size_t length;
	int error;

	/* Allocates one frame buffer for the classified failure. */
	frame = malloc(ACP_FRAME_MAX);
	if (frame == NULL)
		return ENOMEM;

	/* Encodes the failure fields allowed by the protocol's JOB_RESULT row. */
	acp_begin(&writer, frame, ACP_FRAME_MAX, ACP_OP_JOB_RESULT, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, failure->result);
	if (failure->detail[0] != '\0')
		acp_put_text(&writer, ACP_TAG_DETAIL, failure->detail);
	if (failure->claims[0] != '\0')
		acp_put_text(&writer, ACP_TAG_CLAIMS, failure->claims);
	if (failure->retry_after >= ACP_RETRY_AFTER_MIN && failure->retry_after <= ACP_RETRY_AFTER_MAX)
		acp_put_u32(&writer, ACP_TAG_RETRY_AFTER, failure->retry_after);
	if (failure->result == KL_ONLINE_SIGN_IN)
		acp_put_u32(&writer, ACP_TAG_FORGET, failure->forget != 0 ? 1U : 0U);
	length = acp_end(&writer);
	if (length == 0U) {
		pk_crypto_wipe(frame, ACP_FRAME_MAX);
		free(frame);
		return ENOSPC;
	}

	/* Delivers the result and wipes the frame buffer. */
	error = ac_worker_send(job, frame, length);
	pk_crypto_wipe(frame, ACP_FRAME_MAX);
	free(frame);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Sends a successful password verification ACP_OP_JOB_RESULT carrying accepted user and password. */
static int
send_password_ok(
	int job,
	uint32_t request,
	const char *user,
	const char *password)
{
	struct acp_writer writer;
	unsigned char *frame;
	size_t length;
	int error;

	/* Allocates one frame buffer off the stack. */
	frame = malloc(ACP_FRAME_MAX);
	if (frame == NULL)
		return ENOMEM;

	/* Encodes RESULT, USER and the exact accepted password bytes in SECRET. */
	acp_begin(&writer, frame, ACP_FRAME_MAX, ACP_OP_JOB_RESULT, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, KL_ONLINE_OK);
	acp_put_text(&writer, ACP_TAG_USER, user);
	acp_put_bytes(&writer, ACP_TAG_SECRET, password, strlen(password));
	length = acp_end(&writer);
	if (length == 0U) {
		pk_crypto_wipe(frame, ACP_FRAME_MAX);
		free(frame);
		return ENOSPC;
	}

	/* Delivers the result and wipes the frame buffer immediately. */
	error = ac_worker_send(job, frame, length);
	pk_crypto_wipe(frame, ACP_FRAME_MAX);
	free(frame);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Sends a failed password verification ACP_OP_JOB_RESULT carrying result and optional retry_after. */
static int
send_password_failure(
	int job,
	uint32_t request,
	const struct ac_failure *failure)
{
	struct acp_writer writer;
	unsigned char frame[ACP_HEADER_SIZE + 2U * (ACP_ITEM_HEADER_SIZE + 4U)];
	size_t length;
	int error;

	/* Encodes the classified failure code and optional retry_after delay. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_JOB_RESULT, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, failure->result);
	if (failure->retry_after >= ACP_RETRY_AFTER_MIN && failure->retry_after <= ACP_RETRY_AFTER_MAX)
		acp_put_u32(&writer, ACP_TAG_RETRY_AFTER, failure->retry_after);
	length = acp_end(&writer);
	if (length == 0U)
		return ENOSPC;

	/* Delivers the frame over the job socket. */
	error = ac_worker_send(job, frame, length);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

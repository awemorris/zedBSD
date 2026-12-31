/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd's sign-in job (signin.h).
 *
 * The loopback port is opened before the page's URL is given to the store, so
 * that a quick browser finds it listening; the port is closed again as soon as
 * the browser came back, before the code is exchanged for tokens.  Everything
 * the sign-in holds (the random values, the code, the tokens) lives in one
 * allocation that is wiped as a whole when the job ends, and no log carries
 * any of it.
 */

#include "signin.h"
#include "authorize.h"
#include "https.h"
#include "identity.h"
#include "loopback.h"
#include "oauth.h"
#include "protocol.h"
#include "provider.h"
#include "worker.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

#include <keiland/keiland_online_account.h>

/* Everything one sign-in holds; wiped as a whole when it ends. */
struct sign_in {
	int job;
	uint32_t request;
	unsigned service;
	unsigned uses;
	unsigned granted;
	const struct ac_provider *provider;
	struct ac_loopback *loopback;
	struct ac_client client;
	struct ac_proof proof;
	struct ac_redirect redirect;
	struct ac_grant grant;
	struct ac_identity identity;
	struct ac_failure failure;	/* the outcome: result is KL_ONLINE_OK while nothing went wrong */
	char page[ACP_PAGE_MAX + 1U];
	char subject[ACP_SUBJECT_MAX + 1U];
	char address[ACP_ADDRESS_MAX + 1U];
	char claims[ACP_CLAIMS_MAX + 1U];
	char redirect_uri[128];
	char url[ACP_URL_MAX + 1U];
	char admin_url[ACP_URL_MAX + 1U];
	unsigned char frame[ACP_FRAME_MAX];
};

static void sign_in_prepare(struct sign_in *work, const void *body, size_t length);
static void sign_in_admin_page(struct sign_in *work);
static int sign_in_await(struct sign_in *work);
static void sign_in_finish(struct sign_in *work);
static int job_number(const void *body, size_t length, uint16_t tag, unsigned *value);
static int job_text(const void *body, size_t length, uint16_t tag, char *text, size_t size);
static int send_success(struct sign_in *work);
static int send_failure(struct sign_in *work);
static int send_result_code(int job, uint32_t request, uint32_t result);

/*
 * Carries out one ACP_OP_JOB_SIGN_IN.  Returns 0 when its result frame was
 * sent, an errno value when it could not be, or ECANCELED when the store
 * closed the job, which has no result.
 */
int
ac_sign_in_run(
	int job,
	uint32_t request,
	const void *body,
	size_t length)
{
	struct sign_in *work;
	int status;

	/* Takes the working storage off the stack. */
	work = calloc(1U, sizeof(*work));
	if (work == NULL) {
		status = send_result_code(job, request, KL_ONLINE_FAILED);
		return status;
	}
	work->job = job;
	work->request = request;

	/* Makes the page's URL, then waits for the browser and gets the tokens. */
	status = 0;
	sign_in_prepare(work, body, length);
	if (work->failure.result == KL_ONLINE_OK) {
		status = sign_in_await(work);
		if (status != 0)
			goto cleanup;
	}
	if (work->failure.result == KL_ONLINE_OK)
		sign_in_finish(work);

	/* Gives the store the one result of the job. */
	if (work->failure.result == KL_ONLINE_OK)
		status = send_success(work);
	else
		status = send_failure(work);

cleanup:
	/* Closes the port and wipes every secret. */
	ac_loopback_close(work->loopback);
	pk_crypto_wipe(work, sizeof(*work));
	free(work);

	/* Reports whether the result reached the store. */
	if (status != 0)
		return status;

	/* Succeeded: the store has the job's result. */
	return 0;
}

/*
 * Reads the job, opens the loopback port and makes the page's URL.  Leaves
 * the outcome in work->failure.result: KL_ONLINE_OK when the URL is ready.
 */
static void
sign_in_prepare(
	struct sign_in *work,
	const void *body,
	size_t length)
{
	struct ac_authorization asked;
	unsigned port;
	int bad;
	int error;

	/* Everything that goes wrong from here on is a failure unless said otherwise. */
	work->failure.result = KL_ONLINE_FAILED;

	/* Reads what the job is for. */
	bad = job_number(body, length, ACP_TAG_SERVICE, &work->service);
	if (bad == 0)
		bad = job_number(body, length, ACP_TAG_USES, &work->uses);
	if (bad == 0)
		bad = job_text(body, length, ACP_TAG_PAGE, work->page, sizeof(work->page));
	if (bad == 0)
		bad = job_text(body, length, ACP_TAG_SUBJECT, work->subject, sizeof(work->subject));
	if (bad == 0)
		bad = job_text(body, length, ACP_TAG_ADDRESS, work->address, sizeof(work->address));
	if (bad == 0)
		bad = job_text(body, length, ACP_TAG_CLAIMS, work->claims, sizeof(work->claims));
	if (bad != 0)
		return;

	/* Finds the service and its client identifier. */
	work->provider = ac_provider_find(work->service);
	if (work->provider == NULL)
		return;
	error = ac_client_read(ac_providers_path(), work->service, &work->client);
	if (error == ENOENT) {
		work->failure.result = KL_ONLINE_NOT_SET_UP;
		return;
	}
	if (error != 0) {
		syslog(LOG_WARNING, "sign-in for service %u: could not read client settings: %s", work->service, strerror(error));
		return;
	}

	/* Makes the random values and listens before the browser is told where to come back. */
	error = ac_proof_make(&work->proof);
	if (error == 0)
		error = ac_loopback_open(work->provider->redirect_path, &work->loopback);
	if (error != 0) {
		syslog(LOG_WARNING, "sign-in for service %u: could not start: %s", work->service, strerror(error));
		return;
	}
	port = ac_loopback_port(work->loopback);
	error = ac_redirect_uri(work->provider, port, work->redirect_uri, sizeof(work->redirect_uri));
	if (error != 0)
		return;

	/* Writes the page's URL; a known account is named, and claims are sent back. */
	memset(&asked, 0, sizeof(asked));
	asked.provider = work->provider;
	asked.client_id = work->client.id;
	asked.redirect_uri = work->redirect_uri;
	asked.proof = &work->proof;
	asked.uses = work->uses;
	if (work->address[0] != '\0')
		asked.address = work->address;
	if (work->claims[0] != '\0')
		asked.claims = work->claims;
	error = ac_authorize_url(&asked, work->url, sizeof(work->url));
	if (error != 0) {
		syslog(LOG_WARNING, "sign-in for service %u: could not write the page's URL: %s", work->service, strerror(error));
		return;
	}
	sign_in_admin_page(work);

	/* Succeeded: the page is ready to be opened. */
	work->failure.result = KL_ONLINE_OK;
}

/*
 * Writes the URL of the page an administrator approves the program on, when
 * the service has one; it has a state of its own, because it is sent on to
 * someone else and must not carry that of the sign-in.
 */
static void
sign_in_admin_page(
	struct sign_in *work)
{
	uint8_t random[32];
	char state[AC_PROOF_TEXT];
	int error;

	/* Makes the other state. */
	error = pk_crypto_random(random, sizeof(random));
	if (error == 0)
		error = ac_base64url_write(random, sizeof(random), state, sizeof(state));

	/* A service without the page, or one that cannot be written, leaves it empty. */
	if (error == 0)
		(void)ac_admin_url(work->provider, work->client.id, work->uses, work->subject, state, work->admin_url, sizeof(work->admin_url));
	pk_crypto_wipe(random, sizeof(random));
	pk_crypto_wipe(state, sizeof(state));
}

/*
 * Sends the page to open and waits for the browser.  Returns an errno value
 * when the job has no result (ECANCELED, or the page could not be sent);
 * otherwise 0 with the outcome in work->failure.result.
 */
static int
sign_in_await(
	struct sign_in *work)
{
	struct acp_writer writer;
	size_t length;
	int64_t until;
	int error;

	/* Gives the store the page to open. */
	acp_begin(&writer, work->frame, sizeof(work->frame), ACP_OP_JOB_OPEN, work->request);
	acp_put_text(&writer, ACP_TAG_URL, work->url);
	if (work->admin_url[0] != '\0')
		acp_put_text(&writer, ACP_TAG_ADMIN_URL, work->admin_url);
	length = acp_end(&writer);
	if (length == 0U)
		return ENOSPC;
	error = ac_worker_send(work->job, work->frame, length);
	if (error != 0)
		return error;

	/* Waits for the browser; the job socket ending or speaking cancels. */
	until = ac_clock_now_ms() + AC_SIGN_IN_WAIT_MS;
	error = ac_loopback_wait(work->loopback, work->proof.state, work->page, work->job, until, &work->redirect);
	ac_loopback_close(work->loopback);
	work->loopback = NULL;
	if (error == ECANCELED)
		return ECANCELED;
	if (error == ETIMEDOUT) {
		work->failure.result = KL_ONLINE_EXPIRED;
	} else if (error != 0) {
		syslog(LOG_WARNING, "sign-in for service %u: waiting for the browser failed: %s", work->service, strerror(error));
		work->failure.result = KL_ONLINE_FAILED;
	}

	/* Succeeded: the outcome is known. */
	return 0;
}

/*
 * Turns what the browser brought into tokens, the user's identity and the
 * granted uses.  Leaves the outcome in work->failure.result.
 */
static void
sign_in_finish(
	struct sign_in *work)
{
	int error;

	/* The page itself refused. */
	if (work->redirect.error[0] != '\0') {
		ac_sign_in_classify(work->redirect.error, work->redirect.description, &work->failure);
		return;
	}

	/* Exchanges the code for tokens. */
	error = ac_code_exchange(work->provider, &work->client, work->redirect.code, work->proof.verifier, work->redirect_uri, &work->grant, &work->failure);
	if (error != 0) {
		if (work->failure.result == KL_ONLINE_OK)
			work->failure.result = KL_ONLINE_FAILED;
		return;
	}

	/* Reads who signed in, which must be the answer to this very sign-in. */
	error = ac_identity_read(work->provider, work->client.id, work->proof.nonce, work->grant.id_token, &work->identity);
	if (error != 0) {
		syslog(LOG_WARNING, "sign-in for service %u: the identity did not match", work->service);
		work->failure.result = KL_ONLINE_FAILED;
		return;
	}

	/* A reply without scopes grants what was asked (RFC 6749 section 5.1). */
	if (work->grant.scopes[0] == '\0') {
		error = ac_scopes_of_uses(work->provider, work->uses, work->grant.scopes, sizeof(work->grant.scopes));
		if (error != 0) {
			work->failure.result = KL_ONLINE_FAILED;
			return;
		}
	}

	/* A sign-in that was asked for uses and got none of them is refused. */
	work->granted = work->uses & ac_uses_of_scopes(work->provider, work->grant.scopes);
	if (work->uses != 0U && work->granted == 0U) {
		work->failure.result = KL_ONLINE_DECLINED;
		return;
	}

	/* Takes the address and name the profile page gives. */
	ac_identity_complete(work->provider, work->grant.access, &work->identity);
}

/* Reads a required number of the job: 0 or EPROTO. */
static int
job_number(
	const void *body,
	size_t length,
	uint16_t tag,
	unsigned *value)
{
	struct acp_item item;
	uint32_t number;
	int found;
	int error;

	/* The job's table says the item is there. */
	found = ac_worker_item(body, length, tag, &item);
	if (found == 0)
		return EPROTO;
	error = acp_u32(&item, &number);
	if (error != 0)
		return error;
	*value = number;

	/* Succeeded: the number is read. */
	return 0;
}

/* Reads an optional text of the job, empty when absent: 0 or EPROTO. */
static int
job_text(
	const void *body,
	size_t length,
	uint16_t tag,
	char *text,
	size_t size)
{
	struct acp_item item;
	int found;
	int error;

	/* An absent item leaves the text empty. */
	text[0] = '\0';
	found = ac_worker_item(body, length, tag, &item);
	if (found == 0)
		return 0;
	error = acp_text(&item, text, size);
	if (error != 0)
		return error;

	/* Succeeded: the text is read. */
	return 0;
}

/* Sends the result of a sign-in that succeeded: 0 or errno. */
static int
send_success(
	struct sign_in *work)
{
	struct acp_writer writer;
	size_t length;
	int error;

	/* Encodes the tokens, the granted uses and who signed in. */
	acp_begin(&writer, work->frame, sizeof(work->frame), ACP_OP_JOB_RESULT, work->request);
	acp_put_u32(&writer, ACP_TAG_RESULT, KL_ONLINE_OK);
	acp_put_bytes(&writer, ACP_TAG_SECRET, work->grant.access, strlen(work->grant.access));
	acp_put_u32(&writer, ACP_TAG_VALID, work->grant.expires);
	acp_put_text(&writer, ACP_TAG_REFRESH, work->grant.refresh);
	if (work->grant.scopes[0] != '\0')
		acp_put_text(&writer, ACP_TAG_SCOPES, work->grant.scopes);
	acp_put_u32(&writer, ACP_TAG_USES, work->granted);
	if (work->identity.subject[0] != '\0')
		acp_put_text(&writer, ACP_TAG_SUBJECT, work->identity.subject);
	if (work->identity.address[0] != '\0')
		acp_put_text(&writer, ACP_TAG_ADDRESS, work->identity.address);
	if (work->identity.name[0] != '\0')
		acp_put_text(&writer, ACP_TAG_NAME, work->identity.name);
	length = acp_end(&writer);
	if (length == 0U)
		return ENOSPC;

	/* Delivers the frame. */
	error = ac_worker_send(work->job, work->frame, length);
	if (error != 0)
		return error;

	/* Succeeded: the result is sent. */
	return 0;
}

/* Sends the result of a sign-in that failed: 0 or errno. */
static int
send_failure(
	struct sign_in *work)
{
	struct acp_writer writer;
	size_t length;
	int error;

	/* Encodes the reason, and the administrator's page when he is needed. */
	acp_begin(&writer, work->frame, sizeof(work->frame), ACP_OP_JOB_RESULT, work->request);
	acp_put_u32(&writer, ACP_TAG_RESULT, work->failure.result);
	if (work->failure.detail[0] != '\0')
		acp_put_text(&writer, ACP_TAG_DETAIL, work->failure.detail);
	if (work->failure.retry_after >= ACP_RETRY_AFTER_MIN && work->failure.retry_after <= ACP_RETRY_AFTER_MAX)
		acp_put_u32(&writer, ACP_TAG_RETRY_AFTER, work->failure.retry_after);
	if (work->failure.result == KL_ONLINE_ADMIN && work->admin_url[0] != '\0')
		acp_put_text(&writer, ACP_TAG_ADMIN_URL, work->admin_url);
	length = acp_end(&writer);
	if (length == 0U)
		return ENOSPC;

	/* Delivers the frame. */
	error = ac_worker_send(work->job, work->frame, length);
	if (error != 0)
		return error;

	/* Succeeded: the result is sent. */
	return 0;
}

/* Sends a result that carries only a code, when nothing else could be set up: 0 or errno. */
static int
send_result_code(
	int job,
	uint32_t request,
	uint32_t result)
{
	struct acp_writer writer;
	unsigned char frame[ACP_HEADER_SIZE + ACP_ITEM_HEADER_SIZE + 4U];
	size_t length;
	int error;

	/* Encodes the single item. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_JOB_RESULT, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, result);
	length = acp_end(&writer);
	if (length == 0U)
		return ENOSPC;

	/* Delivers it. */
	error = ac_worker_send(job, frame, length);
	if (error != 0)
		return error;

	/* Succeeded: the result is sent. */
	return 0;
}

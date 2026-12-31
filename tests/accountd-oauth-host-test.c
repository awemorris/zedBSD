/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for accountd's HTTPS client, provider settings, OAuth refresh
 * parsing/classification, store refresh coalescing/ordering/version checks and
 * end-to-end token refresh against accountd-stub-server.py.
 *
 * Built in two ways by tests/accountd-oauth-host-test.sh:
 *   - ordinary build (modes "unit", "https", "daemon")
 *   - order-check build with -DAC_ORDER_WRAP (mode "order"), which intercepts
 *     ac_vault_write to prove rotated refresh tokens are saved BEFORE any
 *     client receives the access token, and tests version-mismatch discard,
 *     worker-socket EOF -> OFFLINE, and the 64-entry job waiting queue.
 */

#include "userland/desktop/accountd/https.h"
#include "userland/desktop/accountd/key.h"
#include "userland/desktop/accountd/oauth.h"
#include "userland/desktop/accountd/ops.h"
#include "userland/desktop/accountd/privsep.h"
#include "userland/desktop/accountd/protocol.h"
#include "userland/desktop/accountd/provider.h"
#include "userland/desktop/accountd/records.h"
#include "userland/desktop/accountd/state.h"
#include "userland/desktop/accountd/store.h"
#include "userland/desktop/accountd/vault.h"
#include "userland/base/libpasskey/crypto.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <keiland/keiland_online_account.h>

/* Failure count reported in exit status. */
static unsigned failures;

/* Last frame decoded by read_frame. */
static unsigned char got_frame[ACP_FRAME_MAX];

/* Decoded protocol frame. */
struct frame {
	struct acp_header header;
	const unsigned char *body;
	size_t length;
};

#define CHECK(condition)	check((condition) != 0, __LINE__, #condition)

static void
check(
	int condition,
	int line,
	const char *text)
{
	if (!condition) {
		printf("line %d: %s\n", line, text);
		failures++;
	}
}

#ifndef AC_ORDER_WRAP
static void
sleep_ms(
	int ms)
{
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (long)(ms % 1000) * 1000000L;
	(void)nanosleep(&ts, NULL);
}
#endif

/* ---- protocol helpers ---- */

static int
read_all_timeout(
	int fd,
	unsigned char *bytes,
	size_t size,
	int timeout_ms)
{
	struct pollfd pfd;
	size_t done;
	ssize_t got;

	done = 0U;
	while (done < size) {
		pfd.fd = fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		if (poll(&pfd, 1, timeout_ms) <= 0)
			return -1;
		got = read(fd, bytes + done, size - done);
		if (got <= 0)
			return -1;
		done += (size_t)got;
	}
	return 0;
}

static int
read_frame(
	int fd,
	struct frame *frame)
{
	if (read_all_timeout(fd, got_frame, ACP_HEADER_SIZE, 10000) != 0)
		return -1;
	if (acp_header_read(got_frame, &frame->header) != 0)
		return -1;
	if (read_all_timeout(fd, got_frame + ACP_HEADER_SIZE, frame->header.length - ACP_HEADER_SIZE, 10000) != 0)
		return -1;
	frame->body = got_frame + ACP_HEADER_SIZE;
	frame->length = frame->header.length - ACP_HEADER_SIZE;
	CHECK(acp_check(frame->header.op, frame->body, frame->length) == 0);
	return 0;
}

static int
send_all_fd(
	int fd,
	const unsigned char *bytes,
	size_t length)
{
	size_t done;
	ssize_t sent;

	done = 0U;
	while (done < length) {
		sent = send(fd, bytes + done, length - done, MSG_NOSIGNAL);
		if (sent < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		done += (size_t)sent;
	}
	return 0;
}

static int
item_of(
	const unsigned char *body,
	size_t length,
	uint16_t tag,
	struct acp_item *item)
{
	struct acp_reader reader;

	acp_read(&reader, body, length);
	while (acp_next(&reader, item) == 1) {
		if (item->tag == tag)
			return 1;
	}
	return 0;
}

static long long
number_of(
	const unsigned char *body,
	size_t length,
	uint16_t tag)
{
	struct acp_item item;
	uint32_t small;
	uint64_t wide;

	if (!item_of(body, length, tag, &item))
		return -1;
	if (item.length == 4U && acp_u32(&item, &small) == 0)
		return (long long)small;
	if (item.length == 8U && acp_u64(&item, &wide) == 0)
		return (long long)wide;
	return -1;
}

static int
text_of(
	const unsigned char *body,
	size_t length,
	uint16_t tag,
	char *out,
	size_t room)
{
	struct acp_item item;

	out[0] = '\0';
	if (!item_of(body, length, tag, &item))
		return 0;
	if (item.length >= room)
		return 0;
	memcpy(out, item.data, item.length);
	out[item.length] = '\0';
	return 1;
}

#ifndef AC_ORDER_WRAP

/* ---- mode: unit ---- */

static void
test_client_read(
	const char *base)
{
	struct ac_client client;
	char path[1100];
	char max_val[257];
	char over_val[258];
	FILE *f;

	/* Missing file returns ENOENT. */
	(void)snprintf(path, sizeof(path), "%s/missing.conf", base);
	CHECK(ac_client_read(path, KL_ONLINE_SERVICE_GOOGLE, &client) == ENOENT);

	/* Empty shipped template returns ENOENT for both services. */
	(void)snprintf(path, sizeof(path), "%s/empty.conf", base);
	f = fopen(path, "w");
	CHECK(f != NULL);
	if (f != NULL) {
		fprintf(f, "# comment\n\nmicrosoft.client_id=\ngoogle.client_id=\ngoogle.client_secret=\n");
		(void)fclose(f);
	}
	CHECK(ac_client_read(path, KL_ONLINE_SERVICE_MICROSOFT_WORK, &client) == ENOENT);
	CHECK(ac_client_read(path, KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, &client) == ENOENT);
	CHECK(ac_client_read(path, KL_ONLINE_SERVICE_GOOGLE, &client) == ENOENT);
	CHECK(ac_client_read(path, KL_ONLINE_SERVICE_APPLE, &client) == ENOENT);

	/* Valid Microsoft and Google entries; Microsoft never reads a secret. */
	(void)snprintf(path, sizeof(path), "%s/valid.conf", base);
	f = fopen(path, "w");
	CHECK(f != NULL);
	if (f != NULL) {
		fprintf(f, "microsoft.client_id=ms-id_1.2~3\r\n");
		fprintf(f, "microsoft.client_secret=must-not-read\r\n");
		fprintf(f, "google.client_id=g-id_9.0\n");
		fprintf(f, "google.client_secret=g-sec_~-.\n");
		(void)fclose(f);
	}
	CHECK(ac_client_read(path, KL_ONLINE_SERVICE_MICROSOFT_WORK, &client) == 0);
	CHECK(strcmp(client.id, "ms-id_1.2~3") == 0);
	CHECK(client.secret[0] == '\0');
	CHECK(ac_client_read(path, KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, &client) == 0);
	CHECK(strcmp(client.id, "ms-id_1.2~3") == 0);
	CHECK(client.secret[0] == '\0');
	CHECK(ac_client_read(path, KL_ONLINE_SERVICE_GOOGLE, &client) == 0);
	CHECK(strcmp(client.id, "g-id_9.0") == 0);
	CHECK(strcmp(client.secret, "g-sec_~-.") == 0);

	/* Boundary lengths (256 allowed, 257 rejected) and bad characters rejected. */
	memset(max_val, 'A', 256U);
	max_val[256] = '\0';
	memset(over_val, 'B', 257U);
	over_val[257] = '\0';
	(void)snprintf(path, sizeof(path), "%s/limits.conf", base);
	f = fopen(path, "w");
	CHECK(f != NULL);
	if (f != NULL) {
		fprintf(f, "microsoft.client_id=%s\n", max_val);
		fprintf(f, "google.client_id=%s\n", over_val);
		(void)fclose(f);
	}
	CHECK(ac_client_read(path, KL_ONLINE_SERVICE_MICROSOFT_WORK, &client) == 0);
	CHECK(strcmp(client.id, max_val) == 0);
	CHECK(ac_client_read(path, KL_ONLINE_SERVICE_GOOGLE, &client) == ENOENT);

	(void)snprintf(path, sizeof(path), "%s/badchar.conf", base);
	f = fopen(path, "w");
	CHECK(f != NULL);
	if (f != NULL) {
		fprintf(f, "microsoft.client_id=bad space\n");
		fprintf(f, "google.client_id=good-id\n");
		fprintf(f, "google.client_secret=bad;semi\n");
		(void)fclose(f);
	}
	CHECK(ac_client_read(path, KL_ONLINE_SERVICE_MICROSOFT_WORK, &client) == ENOENT);
	CHECK(ac_client_read(path, KL_ONLINE_SERVICE_GOOGLE, &client) == 0);
	CHECK(strcmp(client.id, "good-id") == 0);
	CHECK(client.secret[0] == '\0');
}

static void
test_form_and_grant(
	void)
{
	struct ac_form form;
	struct ac_grant grant;
	const char *json;

	/* Form encoding preserves unreserved bytes and percent-encodes others. */
	memset(&form, 0, sizeof(form));
	CHECK(ac_form_add(&form, "grant_type", "refresh_token") == 0);
	CHECK(ac_form_add(&form, "scope", "openid offline_access a+b=c&d~._-") == 0);
	CHECK(form.bytes != NULL);
	CHECK(strcmp(form.bytes, "grant_type=refresh_token&scope=openid%20offline_access%20a%2Bb%3Dc%26d~._-") == 0);
	ac_form_free(&form);
	CHECK(form.bytes == NULL && form.length == 0U);

	/* Complete valid grant with case-insensitive bearer. */
	json = "{\"access_token\":\"at-1\",\"token_type\":\"BeArEr\",\"expires_in\":1800,\"refresh_token\":\"rt-1\",\"scope\":\"openid offline_access\",\"id_token\":\"hdr.pay.sig\",\"extra\":123}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) == 0);
	CHECK(strcmp(grant.access, "at-1") == 0);
	CHECK(strcmp(grant.refresh, "rt-1") == 0);
	CHECK(strcmp(grant.scopes, "openid offline_access") == 0);
	CHECK(strcmp(grant.id_token, "hdr.pay.sig") == 0);
	CHECK(grant.expires == 1800U);

	/* expires_in clamping and defaults. */
	json = "{\"access_token\":\"at\",\"token_type\":\"bearer\"}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) == 0 && grant.expires == 3600U);
	json = "{\"access_token\":\"at\",\"token_type\":\"bearer\",\"expires_in\":0}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) == 0 && grant.expires == 60U);
	json = "{\"access_token\":\"at\",\"token_type\":\"bearer\",\"expires_in\":-42}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) == 0 && grant.expires == 60U);
	json = "{\"access_token\":\"at\",\"token_type\":\"bearer\",\"expires_in\":59}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) == 0 && grant.expires == 60U);
	json = "{\"access_token\":\"at\",\"token_type\":\"bearer\",\"expires_in\":86401}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) == 0 && grant.expires == 86400U);
	json = "{\"access_token\":\"at\",\"token_type\":\"bearer\",\"expires_in\":999999999999999999999999}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) == 0 && grant.expires == 86400U);

	/* Abnormal expires_in types and malformed grants must fail. */
	json = "{\"access_token\":\"at\",\"token_type\":\"bearer\",\"expires_in\":\"3600\"}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) != 0);
	json = "{\"access_token\":\"at\",\"token_type\":\"bearer\",\"expires_in\":12.5}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) != 0);
	json = "{\"access_token\":\"at\",\"token_type\":\"bearer\",\"expires_in\":1e3}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) != 0);
	json = "{\"access_token\":\"at\",\"token_type\":\"bearer\",\"expires_in\":true}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) != 0);
	json = "{\"token_type\":\"bearer\",\"expires_in\":3600}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) != 0);
	json = "{\"access_token\":\"\",\"token_type\":\"bearer\"}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) != 0);
	json = "{\"access_token\":\"at\",\"token_type\":\"mac\"}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) != 0);
	json = "{\"access_token\":\"at\"}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) != 0);
	json = "{\"access_token\":\"a\",\"access_token\":\"b\",\"token_type\":\"bearer\"}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) != 0);
	json = "[\"not\",\"object\"]";
	CHECK(ac_grant_parse(json, strlen(json), &grant) != 0);
	json = "{\"access_token\":\"bad\\nline\",\"token_type\":\"bearer\"}";
	CHECK(ac_grant_parse(json, strlen(json), &grant) != 0);
}

static void
classify_case(
	int status,
	unsigned retry_after,
	const char *body,
	struct ac_failure *failure)
{
	struct ac_response response;

	memset(&response, 0, sizeof(response));
	response.status = status;
	response.retry_after = retry_after;
	response.body = (char *)body;
	response.length = body != NULL ? strlen(body) : 0U;
	ac_refresh_classify(0, &response, failure);
}

static void
test_classify(
	void)
{
	struct ac_failure f;
	char long_err[80];
	char big_claims[4200];
	char body[5000];

	/* Transport errors vs HTTP framing errors. */
	ac_refresh_classify(ECONNREFUSED, NULL, &f);
	CHECK(f.result == KL_ONLINE_OFFLINE);
	ac_refresh_classify(ETIMEDOUT, NULL, &f);
	CHECK(f.result == KL_ONLINE_OFFLINE);
	ac_refresh_classify(ECONNABORTED, NULL, &f);
	CHECK(f.result == KL_ONLINE_OFFLINE);
	ac_refresh_classify(EPROTO, NULL, &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 600U);
	ac_refresh_classify(EMSGSIZE, NULL, &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 600U);

	/* 429 and 5xx with and without Retry-After. */
	classify_case(429, 0U, "{}", &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 60U);
	classify_case(429, 25U, "{}", &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 25U);
	classify_case(429, 9999U, "{}", &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 600U);
	classify_case(500, 0U, "<html>err</html>", &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 60U);
	classify_case(503, 90U, "", &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 90U);

	/* temporarily_unavailable and server_error on 400. */
	classify_case(400, 0U, "{\"error\":\"temporarily_unavailable\"}", &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 60U && strcmp(f.detail, "temporarily_unavailable") == 0);
	classify_case(400, 15U, "{\"error\":\"server_error\"}", &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 15U && strcmp(f.detail, "server_error") == 0);

	/* invalid_grant -> SIGN_IN + forget=1 + AADSTS only in detail (never other description text). */
	classify_case(400, 0U,
		      "{\"error\":\"invalid_grant\",\"error_description\":\"AADSTS50173: SENSITIVE_DESC_DO_NOT_LOG\",\"claims\":\"{\\\"k\\\":1}\"}",
		      &f);
	CHECK(f.result == KL_ONLINE_SIGN_IN && f.forget == 1);
	CHECK(strcmp(f.detail, "AADSTS50173") == 0);
	CHECK(strstr(f.detail, "SENSITIVE") == NULL);
	CHECK(strcmp(f.claims, "{\"k\":1}") == 0);

	/* interaction_required, login_required, consent_required -> SIGN_IN + forget=0. */
	classify_case(400, 0U, "{\"error\":\"interaction_required\",\"error_description\":\"SENSITIVE_DESC_DO_NOT_LOG\"}", &f);
	CHECK(f.result == KL_ONLINE_SIGN_IN && f.forget == 0 && strcmp(f.detail, "interaction_required") == 0);
	classify_case(400, 0U, "{\"error\":\"login_required\"}", &f);
	CHECK(f.result == KL_ONLINE_SIGN_IN && f.forget == 0 && strcmp(f.detail, "login_required") == 0);
	classify_case(400, 0U, "{\"error\":\"consent_required\"}", &f);
	CHECK(f.result == KL_ONLINE_SIGN_IN && f.forget == 0 && strcmp(f.detail, "consent_required") == 0);

	/* invalid_client, unauthorized_client, invalid_request, invalid_scope -> SERVER 600. */
	classify_case(400, 0U, "{\"error\":\"invalid_client\"}", &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 600U && strcmp(f.detail, "invalid_client") == 0);
	classify_case(400, 0U, "{\"error\":\"unauthorized_client\"}", &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 600U);
	classify_case(400, 0U, "{\"error\":\"invalid_request\"}", &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 600U);
	classify_case(400, 0U, "{\"error\":\"invalid_scope\"}", &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 600U);

	/* Redirect (3xx), other 4xx, unreadable body, invalid/overlong error word, overlong claims. */
	classify_case(302, 0U, "", &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 600U);
	classify_case(403, 0U, "not-json", &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 600U && f.detail[0] == '\0');
	classify_case(400, 0U, "{\"error\":\"bad!word\",\"error_description\":\"SENSITIVE_DESC_DO_NOT_LOG\"}", &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 600U && f.detail[0] == '\0');
	memset(long_err, 'a', 65U);
	long_err[65] = '\0';
	(void)snprintf(body, sizeof(body), "{\"error\":\"%s\"}", long_err);
	classify_case(400, 0U, body, &f);
	CHECK(f.result == KL_ONLINE_SERVER && f.retry_after == 600U && f.detail[0] == '\0');
	memset(big_claims, 'c', 4097U);
	big_claims[4097] = '\0';
	(void)snprintf(body, sizeof(body), "{\"error\":\"interaction_required\",\"claims\":\"%s\"}", big_claims);
	classify_case(400, 0U, body, &f);
	CHECK(f.result == KL_ONLINE_SIGN_IN && f.claims[0] == '\0');
}

static void
test_clocks(
	void)
{
	struct ac_token token;
	struct ac_hold hold;
	struct timespec steady;
	uint32_t retry;

	/* Token lifetime tracks the sooner of monotonic and real clocks. */
	memset(&token, 0, sizeof(token));
	token.value = "tok";
	token.length = 3U;
	token.good.tv_sec = 2000;
	token.good.tv_nsec = 500000000L;
	token.good_real = 10000;
	token.given.tv_sec = 1000;
	token.given.tv_nsec = 0;
	token.renewed = 1;

	steady.tv_sec = 1699;
	steady.tv_nsec = 500000000L;
	CHECK(ac_token_left_at(&token, &steady, 9000) == 301);
	steady.tv_sec = 1700;
	CHECK(ac_token_left_at(&token, &steady, 9000) == 300);
	/* Calendar clock jumping ahead (sleep) cuts remaining time immediately. */
	steady.tv_sec = 1100;
	CHECK(ac_token_left_at(&token, &steady, 9800) == 200);
	CHECK(ac_token_left_at(&token, &steady, 10050) == 0);

	/* Rejection cooldown lasts 300 seconds on CLOCK_MONOTONIC. */
	steady.tv_sec = 1299;
	steady.tv_nsec = 999999999L;
	CHECK(ac_token_refused_recently_at(&token, &steady) == 1);
	steady.tv_sec = 1300;
	steady.tv_nsec = 0;
	CHECK(ac_token_refused_recently_at(&token, &steady) == 0);
	token.renewed = 0;
	steady.tv_sec = 1001;
	CHECK(ac_token_refused_recently_at(&token, &steady) == 0);

	/* Failure hold expires cleanly and reports remaining Retry-After. */
	memset(&hold, 0, sizeof(hold));
	hold.result = KL_ONLINE_SERVER;
	hold.until.tv_sec = 5060;
	hold.until.tv_nsec = 0;
	steady.tv_sec = 5000;
	steady.tv_nsec = 0;
	retry = 0U;
	CHECK(ac_hold_active_at(&hold, &steady, &retry) == 1 && retry == 60U);
	steady.tv_sec = 5059;
	steady.tv_nsec = 500000000L;
	CHECK(ac_hold_active_at(&hold, &steady, &retry) == 1 && retry == 1U);
	steady.tv_sec = 5060;
	steady.tv_nsec = 0;
	CHECK(ac_hold_active_at(&hold, &steady, &retry) == 0);
}

/* ---- mode: https ---- */

static void
run_https_tests(
	const char *ca_file,
	unsigned raw_port,
	unsigned wrong_host_port,
	unsigned expired_port,
	unsigned unknown_ca_port,
	unsigned closed_port)
{
	struct ac_endpoint ep;
	struct ac_response resp;
	struct ac_grant grant;
	struct ac_failure fail;
	int err;

	/* Closed port -> transport error -> OFFLINE. */
	memset(&ep, 0, sizeof(ep));
	ep.host = "127.0.0.1";
	ep.port = closed_port;
	ep.path = "/";
	ep.ca_file = ca_file;
	err = ac_https_exchange(&ep, "GET", "/", NULL, NULL, 0U, &resp);
	CHECK(err != 0);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_OFFLINE);

	/* Wrong-host certificate (both IP and DNS host name) -> OFFLINE. */
	ep.port = wrong_host_port;
	ep.host = "127.0.0.1";
	err = ac_https_exchange(&ep, "GET", "/", NULL, NULL, 0U, &resp);
	CHECK(err != 0);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_OFFLINE);
	ep.host = "localhost";
	err = ac_https_exchange(&ep, "GET", "/", NULL, NULL, 0U, &resp);
	CHECK(err != 0);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_OFFLINE);

	/* Expired certificate -> OFFLINE. */
	ep.host = "127.0.0.1";
	ep.port = expired_port;
	err = ac_https_exchange(&ep, "GET", "/", NULL, NULL, 0U, &resp);
	CHECK(err != 0);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_OFFLINE);

	/* Unknown CA -> OFFLINE. */
	ep.port = unknown_ca_port;
	err = ac_https_exchange(&ep, "GET", "/", NULL, NULL, 0U, &resp);
	CHECK(err != 0);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_OFFLINE);

	/* Valid CA: verify both IP ("127.0.0.1") and DNS ("localhost") succeed against matching SAN. */
	ep.port = raw_port;
	ep.host = "localhost";
	err = ac_https_exchange(&ep, "GET", "/extra-after-cl", NULL, NULL, 0U, &resp);
	CHECK(err == 0 && resp.status == 200);
	if (err == 0) {
		CHECK(ac_grant_parse(resp.body, resp.length, &grant) == 0);
		CHECK(strcmp(grant.access, "tok-extra") == 0);
		ac_response_free(&resp);
	}
	ep.host = "127.0.0.1";

	/* A header block of 32 KiB passes; one over 64 KiB fails as SERVER. */
	err = ac_https_exchange(&ep, "GET", "/hdr-32k-ok", NULL, NULL, 0U, &resp);
	CHECK(err == 0 && resp.status == 200);
	if (err == 0)
		ac_response_free(&resp);
	err = ac_https_exchange(&ep, "GET", "/hdr-64k-over", NULL, NULL, 0U, &resp);
	CHECK(err != 0);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_SERVER && fail.retry_after == 600U);

	/* Body 256 KB exact passes; 256 KB + 1 fails as SERVER. */
	err = ac_https_exchange(&ep, "GET", "/body-256k-ok", NULL, NULL, 0U, &resp);
	CHECK(err == 0 && resp.status == 200 && resp.length == 262144U);
	if (err == 0) {
		CHECK(ac_grant_parse(resp.body, resp.length, &grant) == 0);
		CHECK(strcmp(grant.access, "tok-256k") == 0);
		ac_response_free(&resp);
	}
	err = ac_https_exchange(&ep, "GET", "/body-256k-over", NULL, NULL, 0U, &resp);
	CHECK(err != 0);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_SERVER);

	/* Duplicate Content-Length, Content-Length + chunked, non-numeric Content-Length -> SERVER. */
	err = ac_https_exchange(&ep, "GET", "/dup-cl", NULL, NULL, 0U, &resp);
	CHECK(err != 0);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_SERVER);
	err = ac_https_exchange(&ep, "GET", "/cl-and-chunked", NULL, NULL, 0U, &resp);
	CHECK(err != 0);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_SERVER);
	err = ac_https_exchange(&ep, "GET", "/bad-cl", NULL, NULL, 0U, &resp);
	CHECK(err != 0);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_SERVER);

	/* Chunked: valid multi-chunk + extension + trailer + ignored tail, and invalid chunked replies. */
	err = ac_https_exchange(&ep, "GET", "/chunked-ok", NULL, NULL, 0U, &resp);
	CHECK(err == 0 && resp.status == 200);
	if (err == 0) {
		CHECK(ac_grant_parse(resp.body, resp.length, &grant) == 0);
		CHECK(strcmp(grant.access, "tok-chunked") == 0 && grant.expires == 120U);
		ac_response_free(&resp);
	}
	err = ac_https_exchange(&ep, "GET", "/chunked-bad-size", NULL, NULL, 0U, &resp);
	CHECK(err != 0);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_SERVER);
	err = ac_https_exchange(&ep, "GET", "/chunked-bad-crlf", NULL, NULL, 0U, &resp);
	CHECK(err != 0);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_SERVER);
	err = ac_https_exchange(&ep, "GET", "/chunked-over-256k", NULL, NULL, 0U, &resp);
	CHECK(err != 0);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_SERVER);

	/* Truncated headers, Content-Length body and chunked body -> OFFLINE. */
	err = ac_https_exchange(&ep, "GET", "/trunc-hdr", NULL, NULL, 0U, &resp);
	CHECK(err == ECONNRESET);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_OFFLINE);
	err = ac_https_exchange(&ep, "GET", "/trunc-cl", NULL, NULL, 0U, &resp);
	CHECK(err == ECONNRESET);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_OFFLINE);
	err = ac_https_exchange(&ep, "GET", "/trunc-chunked", NULL, NULL, 0U, &resp);
	CHECK(err == ECONNRESET);
	ac_refresh_classify(err, NULL, &fail);
	CHECK(fail.result == KL_ONLINE_OFFLINE);

	/* One byte at a time (Content-Length and chunked). */
	err = ac_https_exchange(&ep, "GET", "/one-byte-cl", NULL, NULL, 0U, &resp);
	CHECK(err == 0 && resp.status == 200);
	if (err == 0) {
		CHECK(ac_grant_parse(resp.body, resp.length, &grant) == 0);
		CHECK(strcmp(grant.access, "tok-one-byte") == 0 && grant.expires == 900U);
		ac_response_free(&resp);
	}
	err = ac_https_exchange(&ep, "GET", "/one-byte-chunked", NULL, NULL, 0U, &resp);
	CHECK(err == 0 && resp.status == 200);
	if (err == 0) {
		CHECK(ac_grant_parse(resp.body, resp.length, &grant) == 0);
		CHECK(strcmp(grant.access, "tok-1b-chk") == 0);
		ac_response_free(&resp);
	}

	/* Redirect (302) is not followed and classifies as SERVER (600s). */
	err = ac_https_exchange(&ep, "GET", "/redirect-302", NULL, NULL, 0U, &resp);
	CHECK(err == 0 && resp.status == 302);
	if (err == 0) {
		ac_refresh_classify(0, &resp, &fail);
		CHECK(fail.result == KL_ONLINE_SERVER && fail.retry_after == 600U);
		ac_response_free(&resp);
	}

	/* 429 Retry-After header propagates into response and classification. */
	err = ac_https_exchange(&ep, "GET", "/retry-after-429", NULL, NULL, 0U, &resp);
	CHECK(err == 0 && resp.status == 429 && resp.retry_after == 42U);
	if (err == 0) {
		ac_refresh_classify(0, &resp, &fail);
		CHECK(fail.result == KL_ONLINE_SERVER && fail.retry_after == 42U);
		ac_response_free(&resp);
	}
}

/* ---- mode: daemon (end-to-end against accountd-test + accountd-stub-server.py) ---- */

struct daemon_proc {
	pid_t pid;
	pid_t children[8];
	unsigned child_count;
	char dir[1024];
	char sock[1100];
	char conf[1100];
	char log[1100];
};

/*
 * Tracked daemon and child PIDs started by this test process so an error exit
 * or termination signal stops only our own processes.
 */
static pid_t tracked_daemon_pid;
static pid_t tracked_child_pids[16];
static unsigned tracked_child_count;

static pid_t parent_of(pid_t process);
static unsigned children_of(pid_t parent, pid_t *children, unsigned room);
static int gone_within(pid_t process, int milliseconds);
static void record_daemon_tree(struct daemon_proc *d);
static void cleanup_tracked_daemon(void);
static void on_term_signal(int number);

/* The parent process ID of a living non-zombie process from /proc, or -1. */
static pid_t
parent_of(
	pid_t process)
{
	char path[64];
	char text[512];
	const char *after;
	FILE *file;
	size_t got;
	char state;
	int parent;

	/* Reads the stat entry and parses state and parent PID after the command name. */
	(void)snprintf(path, sizeof(path), "/proc/%ld/stat", (long)process);
	file = fopen(path, "r");
	if (file == NULL)
		return -1;
	got = fread(text, 1U, sizeof(text) - 1U, file);
	(void)fclose(file);
	text[got] = '\0';
	after = strrchr(text, ')');
	if (after == NULL || sscanf(after + 1, " %c %d", &state, &parent) != 2 || state == 'Z')
		return -1;

	/* Succeeded: reports the living process's parent PID. */
	return (pid_t)parent;
}

/* Lists the living direct children of parent from /proc; returns how many. */
static unsigned
children_of(
	pid_t parent,
	pid_t *children,
	unsigned room)
{
	struct dirent *entry;
	DIR *directory;
	unsigned count;
	long number;
	pid_t of;

	/* Scans numeric /proc entries whose parent matches parent. */
	count = 0U;
	directory = opendir("/proc");
	if (directory == NULL)
		return 0U;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		number = strtol(entry->d_name, NULL, 10);
		if (number <= 0)
			continue;
		of = parent_of((pid_t)number);
		if (of == parent && count < room)
			children[count++] = (pid_t)number;
	}
	(void)closedir(directory);

	/* Succeeded: reports the number of matching children. */
	return count;
}

/* Whether a process exits within the given milliseconds. */
static int
gone_within(
	pid_t process,
	int milliseconds)
{
	int rounds;
	int i;
	int status;

	/* Polls existence and /proc state every 10 ms until gone or timed out. */
	rounds = (milliseconds + 9) / 10;
	if (rounds < 1)
		rounds = 1;
	for (i = 0; i < rounds; i++) {
		status = kill(process, 0);
		if (status != 0 && errno == ESRCH)
			return 1;
		if (parent_of(process) == -1)
			return 1;
		sleep_ms(10);
	}

	/* Reports that the process is still running. */
	return 0;
}

/* Records the daemon's current direct children and grandchildren into tracked_child_pids. */
static void
record_daemon_tree(
	struct daemon_proc *d)
{
	pid_t grand[8];
	unsigned gcount;
	unsigned i;
	unsigned j;

	/* Records direct children (store and workers' parent) first. */
	d->child_count = 0U;
	tracked_child_count = 0U;
	if (d->pid <= 0)
		return;
	d->child_count = children_of(d->pid, d->children, 8U);
	for (i = 0U; i < d->child_count; i++) {
		if (tracked_child_count < 16U)
			tracked_child_pids[tracked_child_count++] = d->children[i];
		gcount = children_of(d->children[i], grand, 8U);
		for (j = 0U; j < gcount; j++) {
			if (tracked_child_count < 16U)
				tracked_child_pids[tracked_child_count++] = grand[j];
		}
	}
}

/* Stops only the daemon and tracked child PIDs launched by this test. */
static void
cleanup_tracked_daemon(
	void)
{
	pid_t current[8];
	unsigned count;
	unsigned i;

	/* Stops any still-living direct children discovered from /proc first. */
	if (tracked_daemon_pid > 0) {
		count = children_of(tracked_daemon_pid, current, 8U);
		for (i = 0U; i < count; i++)
			(void)kill(current[i], SIGKILL);
		(void)kill(tracked_daemon_pid, SIGKILL);
		(void)waitpid(tracked_daemon_pid, NULL, 0);
		tracked_daemon_pid = 0;
	}

	/* Stops any previously recorded children or workers that survived. */
	for (i = 0U; i < tracked_child_count; i++) {
		if (tracked_child_pids[i] > 0) {
			(void)kill(tracked_child_pids[i], SIGKILL);
			tracked_child_pids[i] = 0;
		}
	}
	tracked_child_count = 0U;
}

/* Signal handler that kills only tracked test daemon PIDs before terminating. */
static void
on_term_signal(
	int number)
{
	unsigned i;

	/* Uses only async-signal-safe kill() on recorded PIDs. */
	if (tracked_daemon_pid > 0)
		(void)kill(tracked_daemon_pid, SIGKILL);
	for (i = 0U; i < tracked_child_count; i++) {
		if (tracked_child_pids[i] > 0)
			(void)kill(tracked_child_pids[i], SIGKILL);
	}
	_exit(128 + number);
}

static int
connect_sock(
	const char *path)
{
	struct sockaddr_un addr;
	int fd;

	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	(void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
		(void)close(fd);
		return -1;
	}
	return fd;
}

static int
daemon_start(
	struct daemon_proc *d,
	const char *program,
	const char *base,
	const char *conf_path)
{
	int fd;
	int out;
	int i;

	d->pid = -1;
	d->child_count = 0U;
	(void)snprintf(d->dir, sizeof(d->dir), "%s/db", base);
	(void)snprintf(d->sock, sizeof(d->sock), "%s/sock", base);
	(void)snprintf(d->conf, sizeof(d->conf), "%s", conf_path);
	(void)snprintf(d->log, sizeof(d->log), "%s/daemon.log", base);
	(void)fflush(stdout);
	d->pid = fork();
	if (d->pid == 0) {
		out = open(d->log, O_WRONLY | O_CREAT | O_APPEND, 0600);
		if (out >= 0) {
			(void)dup2(out, 1);
			(void)dup2(out, 2);
			(void)close(out);
		}
		execl(program, program, "-d", "-s", d->sock, "-D", d->dir, "-P", d->conf, (char *)NULL);
		_exit(127);
	}
	if (d->pid > 0)
		tracked_daemon_pid = d->pid;
	for (i = 0; i < 1000; i++) {
		fd = connect_sock(d->sock);
		if (fd >= 0) {
			(void)close(fd);
			record_daemon_tree(d);
			return 0;
		}
		sleep_ms(10);
	}
	CHECK(0 && "accountd-test did not start");
	cleanup_tracked_daemon();
	d->pid = -1;
	return -1;
}

static void
daemon_stop(
	struct daemon_proc *d,
	int sig)
{
	int vanished[16];
	int rounds;
	int round;
	int remaining;
	int alive_status;
	pid_t parent;
	unsigned i;
	int status;

	/* Snapshots the daemon's children before stopping so survival can be checked and cleaned up. */
	record_daemon_tree(d);
	if (sig == SIGKILL)
		CHECK(d->child_count == 2U);

	(void)kill(d->pid, sig);
	CHECK(waitpid(d->pid, &status, 0) == d->pid);
	tracked_daemon_pid = 0;
	if (sig == SIGTERM)
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

	/* Marks invalid entries as vanished and polls all valid children against one 5-second deadline. */
	for (i = 0U; i < tracked_child_count; i++) {
		if (tracked_child_pids[i] <= 0)
			vanished[i] = 1;
		else
			vanished[i] = 0;
	}

	rounds = 500;
	for (round = 0; round < rounds; round++) {
		remaining = 0;
		for (i = 0U; i < tracked_child_count; i++) {
			if (vanished[i] != 0)
				continue;
			alive_status = kill(tracked_child_pids[i], 0);
			if (alive_status != 0 && errno == ESRCH) {
				vanished[i] = 1;
				continue;
			}
			parent = parent_of(tracked_child_pids[i]);
			if (parent == -1) {
				vanished[i] = 1;
				continue;
			}
			remaining = 1;
		}
		if (remaining == 0)
			break;
		sleep_ms(10);
	}

	/* Verifies every tracked child exited within 5 seconds, and stops any leftover by PID. */
	for (i = 0U; i < tracked_child_count; i++) {
		if (tracked_child_pids[i] <= 0)
			continue;
		CHECK(vanished[i]);
		if (!vanished[i]) {
			(void)kill(tracked_child_pids[i], SIGKILL);
			(void)gone_within(tracked_child_pids[i], 2000);
		}
		tracked_child_pids[i] = 0;
	}
	tracked_child_count = 0U;
	d->child_count = 0U;
	d->pid = -1;
}

static void
write_text_file(
	const char *path,
	const char *text)
{
	char tmp[1200];
	FILE *f;

	(void)snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	f = fopen(tmp, "w");
	CHECK(f != NULL);
	if (f != NULL) {
		(void)fputs(text, f);
		(void)fclose(f);
		CHECK(rename(tmp, path) == 0);
	}
}

static int
read_stat_int(
	const char *stats_file,
	const char *key)
{
	char buf[2048];
	char pat[128];
	const char *p;
	FILE *f;
	size_t n;

	f = fopen(stats_file, "r");
	if (f == NULL)
		return -1;
	n = fread(buf, 1U, sizeof(buf) - 1U, f);
	(void)fclose(f);
	buf[n] = '\0';
	(void)snprintf(pat, sizeof(pat), "\"%s\":", key);
	p = strstr(buf, pat);
	if (p == NULL)
		return -1;
	p += strlen(pat);
	while (*p == ' ')
		p++;
	if (strncmp(p, "true", 4U) == 0)
		return 1;
	if (strncmp(p, "false", 5U) == 0)
		return 0;
	return (int)strtol(p, NULL, 10);
}

static int
seed_one_account(
	const char *db_dir,
	unsigned service,
	unsigned uses,
	const char *address,
	const char *refresh,
	const char *scopes,
	char out_id[33])
{
	static struct ac_user user;
	struct ac_account *acct;
	unsigned char key[AC_KEY_SIZE];
	struct passwd *pw;
	int base;
	int users;
	int err;

	pw = getpwuid(getuid());
	if (pw == NULL)
		return ENOENT;
	base = open(db_dir, O_RDONLY | O_DIRECTORY);
	if (base < 0)
		return errno;
	users = openat(base, "users", O_RDONLY | O_DIRECTORY);
	if (users < 0) {
		(void)close(base);
		return errno;
	}
	err = ac_key_open(base, key);
	if (err == 0)
		err = ac_vault_read(users, key, getuid(), pw->pw_name, &user);
	if (err == 0) {
		err = ac_account_add(&user, &acct);
		if (err == 0) {
			acct->service = service;
			acct->uses = uses;
			acct->state = KL_ONLINE_OK;
			acct->created = 1000;
			acct->used = 1000;
			(void)snprintf(acct->subject, sizeof(acct->subject), "sub-%s", address);
			(void)snprintf(acct->address, sizeof(acct->address), "%s", address);
			(void)snprintf(acct->name, sizeof(acct->name), "User");
			(void)snprintf(acct->secret, sizeof(acct->secret), "%s", refresh);
			(void)snprintf(acct->scopes, sizeof(acct->scopes), "%s", scopes);
			memcpy(out_id, acct->id, 33U);
			err = ac_vault_write(users, key, &user, 1);
		}
		ac_user_free(&user);
	}
	pk_crypto_wipe(key, sizeof(key));
	(void)close(users);
	(void)close(base);
	return err;
}

static int
read_vault_account(
	const char *db_dir,
	const char *id,
	struct ac_account *out)
{
	static struct ac_user user;
	const struct ac_account *acct;
	unsigned char key[AC_KEY_SIZE];
	struct passwd *pw;
	int base;
	int users;
	int err;

	memset(out, 0, sizeof(*out));
	pw = getpwuid(getuid());
	if (pw == NULL)
		return ENOENT;
	base = open(db_dir, O_RDONLY | O_DIRECTORY);
	if (base < 0)
		return errno;
	users = openat(base, "users", O_RDONLY | O_DIRECTORY);
	if (users < 0) {
		(void)close(base);
		return errno;
	}
	err = ac_key_open(base, key);
	if (err == 0)
		err = ac_vault_read(users, key, getuid(), pw->pw_name, &user);
	if (err == 0) {
		acct = ac_account_find(&user, id);
		if (acct == NULL)
			err = ENOENT;
		else
			*out = *acct;
		ac_user_free(&user);
	}
	pk_crypto_wipe(key, sizeof(key));
	(void)close(users);
	(void)close(base);
	return err;
}

static int
rewrite_vault_refresh(
	const char *db_dir,
	const char *id,
	const char *new_refresh)
{
	static struct ac_user user;
	struct ac_account *acct;
	unsigned char key[AC_KEY_SIZE];
	struct passwd *pw;
	int base;
	int users;
	int err;

	pw = getpwuid(getuid());
	if (pw == NULL)
		return ENOENT;
	base = open(db_dir, O_RDONLY | O_DIRECTORY);
	if (base < 0)
		return errno;
	users = openat(base, "users", O_RDONLY | O_DIRECTORY);
	if (users < 0) {
		(void)close(base);
		return errno;
	}
	err = ac_key_open(base, key);
	if (err == 0)
		err = ac_vault_read(users, key, getuid(), pw->pw_name, &user);
	if (err == 0) {
		acct = ac_account_find(&user, id);
		if (acct == NULL) {
			err = ENOENT;
		} else {
			(void)snprintf(acct->secret, sizeof(acct->secret), "%s", new_refresh);
			err = ac_vault_write(users, key, &user, 1);
		}
		ac_user_free(&user);
	}
	pk_crypto_wipe(key, sizeof(key));
	(void)close(users);
	(void)close(base);
	return err;
}

static void
send_token_req(
	int fd,
	uint32_t req,
	const char *id,
	uint32_t use,
	uint64_t rejected)
{
	struct acp_writer writer;
	unsigned char buf[256];
	size_t len;

	acp_begin(&writer, buf, sizeof(buf), ACP_OP_TOKEN, req);
	acp_put_text(&writer, ACP_TAG_ID, id);
	acp_put_u32(&writer, ACP_TAG_USES, use);
	if (rejected != 0U)
		acp_put_u64(&writer, ACP_TAG_SERIAL, rejected);
	len = acp_end(&writer);
	CHECK(len != 0U && send_all_fd(fd, buf, len) == 0);
}

static void
send_list_req(
	int fd,
	uint32_t req)
{
	struct acp_writer writer;
	unsigned char buf[64];
	size_t len;

	acp_begin(&writer, buf, sizeof(buf), ACP_OP_LIST, req);
	len = acp_end(&writer);
	CHECK(len != 0U && send_all_fd(fd, buf, len) == 0);
}

static void
run_daemon_tests(
	const char *daemon_bin,
	const char *base,
	const char *mode_file,
	const char *stats_file)
{
	struct daemon_proc d;
	struct ac_account disk_acct;
	struct frame f;
	char conf[1100];
	char subdir[1100];
	char users_dir[1200];
	char user_file[1280];
	char gone_file[1300];
	char ms_id[33];
	char msp_id[33];
	char g_id[33];
	char tok0[256];
	char tok_i[256];
	char detail[129];
	char expected_rt[64];
	int clients[10];
	int watcher;
	int before;
	int after;
	int rseq;
	int i;
	uint64_t serial0;
	uint64_t s1;
	uint64_t s2;
	struct stat st;

	/* Writes the test providers.conf with both Microsoft and Google client IDs (and Google secret). */
	(void)snprintf(conf, sizeof(conf), "%s/providers.conf", base);
	write_text_file(conf,
			"microsoft.client_id=ms-test-client\n"
			"google.client_id=g-test-client\n"
			"google.client_secret=g-test-secret-val\n");

	/* --- Sub-run 1: coalescing (5 mail + 5 calendar), offline_access, Google no-refresh, rejected, save failure --- */
	(void)snprintf(subdir, sizeof(subdir), "%s/run1", base);
	CHECK(mkdir(subdir, 0700) == 0);
	if (daemon_start(&d, daemon_bin, subdir, conf) != 0)
		return;

	/* Seed Microsoft Work (WITHOUT offline_access in stored scopes), Microsoft Personal (WITH offline_access), Google. */
	CHECK(seed_one_account(d.dir, KL_ONLINE_SERVICE_MICROSOFT_WORK,
			       KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR,
			       "msw@example.com", "rt-msw-init",
			       "openid profile User.Read Mail.ReadWrite Mail.Send Calendars.ReadWrite", ms_id) == 0);
	CHECK(seed_one_account(d.dir, KL_ONLINE_SERVICE_MICROSOFT_PERSONAL,
			       KL_ONLINE_USE_MAIL,
			       "msp@example.com", "rt-msp-init",
			       "openid profile offline_access User.Read Mail.ReadWrite Mail.Send", msp_id) == 0);
	CHECK(seed_one_account(d.dir, KL_ONLINE_SERVICE_GOOGLE,
			       KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR,
			       "g@example.com", "rt-google-init",
			       "openid email profile https://www.googleapis.com/auth/gmail.modify", g_id) == 0);

	/* 5 mail + 5 calendar concurrent requests for Microsoft Work -> 1 stub call, all 10 get identical token, offline_access appended. */
	before = read_stat_int(stats_file, "count");
	write_text_file(mode_file, "{\"mode\":\"ok\",\"delay_ms\":150}");
	for (i = 0; i < 10; i++) {
		clients[i] = connect_sock(d.sock);
		CHECK(clients[i] >= 0);
	}
	for (i = 0; i < 10; i++)
		send_token_req(clients[i], (uint32_t)(100 + i), ms_id, i < 5 ? KL_ONLINE_USE_MAIL : KL_ONLINE_USE_CALENDAR, 0U);
	tok0[0] = '\0';
	serial0 = 0U;
	for (i = 0; i < 10; i++) {
		CHECK(read_frame(clients[i], &f) == 0);
		CHECK(f.header.op == ACP_OP_SECRET && f.header.request == (uint32_t)(100 + i));
		CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == 0);
		CHECK(number_of(f.body, f.length, ACP_TAG_PASSWORD) == 0);
		CHECK(text_of(f.body, f.length, ACP_TAG_SECRET, tok_i, sizeof(tok_i)));
		if (i == 0) {
			memcpy(tok0, tok_i, sizeof(tok0));
			serial0 = (uint64_t)number_of(f.body, f.length, ACP_TAG_SERIAL);
			CHECK(serial0 != 0U && tok0[0] != '\0');
		} else {
			CHECK(strcmp(tok_i, tok0) == 0);
			CHECK((uint64_t)number_of(f.body, f.length, ACP_TAG_SERIAL) == serial0);
		}
		(void)close(clients[i]);
	}
	after = read_stat_int(stats_file, "count");
	CHECK(after == before + 1);
	CHECK(read_stat_int(stats_file, "has_offline_access") == 1);
	CHECK(read_stat_int(stats_file, "offline_word_count") == 1);
	CHECK(read_stat_int(stats_file, "has_client_secret") == 0);
	rseq = read_stat_int(stats_file, "issued_refresh_seq");
	CHECK(rseq >= 1);
	(void)snprintf(expected_rt, sizeof(expected_rt), "rt-rotated-%d", rseq);
	CHECK(read_vault_account(d.dir, ms_id, &disk_acct) == 0);
	CHECK(strcmp(disk_acct.secret, expected_rt) == 0);

	/* Microsoft Personal (already had offline_access) does not duplicate offline_access. */
	watcher = connect_sock(d.sock);
	CHECK(watcher >= 0);
	write_text_file(mode_file, "{\"mode\":\"ok\"}");
	send_token_req(watcher, 200U, msp_id, KL_ONLINE_USE_MAIL, 0U);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_SECRET);
	CHECK(read_stat_int(stats_file, "has_offline_access") == 1);
	CHECK(read_stat_int(stats_file, "offline_word_count") == 1);

	/* Google refresh: sends client_secret, does NOT send scope, keeps existing refresh token when reply omits it. */
	write_text_file(mode_file, "{\"mode\":\"no_refresh\"}");
	before = read_stat_int(stats_file, "count");
	send_token_req(watcher, 201U, g_id, KL_ONLINE_USE_MAIL, 0U);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_SECRET);
	CHECK(read_stat_int(stats_file, "count") == before + 1);
	CHECK(read_stat_int(stats_file, "has_client_secret") == 1);
	CHECK(read_stat_int(stats_file, "has_scope") == 0);
	s1 = (uint64_t)number_of(f.body, f.length, ACP_TAG_SERIAL);
	CHECK(text_of(f.body, f.length, ACP_TAG_SECRET, tok0, sizeof(tok0)));
	CHECK(read_vault_account(d.dir, g_id, &disk_acct) == 0);
	CHECK(strcmp(disk_acct.secret, "rt-google-init") == 0);

	/* rejected: old serial returns cached token without refreshing; current serial refreshes; re-rejecting replacement returns SERVER (300s) and keeps state OK. */
	before = read_stat_int(stats_file, "count");
	send_token_req(watcher, 202U, g_id, KL_ONLINE_USE_MAIL, s1 - 1U);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_SECRET);
	CHECK((uint64_t)number_of(f.body, f.length, ACP_TAG_SERIAL) == s1);
	CHECK(read_stat_int(stats_file, "count") == before);

	send_token_req(watcher, 203U, g_id, KL_ONLINE_USE_MAIL, s1);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_SECRET);
	s2 = (uint64_t)number_of(f.body, f.length, ACP_TAG_SERIAL);
	CHECK(s2 != s1 && read_stat_int(stats_file, "count") == before + 1);

	send_token_req(watcher, 204U, g_id, KL_ONLINE_USE_MAIL, s2);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_END);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_SERVER);
	CHECK(number_of(f.body, f.length, ACP_TAG_RETRY_AFTER) == 300);
	CHECK(read_stat_int(stats_file, "count") == before + 1);
	CHECK(read_vault_account(d.dir, g_id, &disk_acct) == 0 && disk_acct.state == KL_ONLINE_OK);

	/* Save failure: chmod users 0500, refresh rotates token -> client STILL gets access token, next refresh saves it once writable again. */
	(void)snprintf(users_dir, sizeof(users_dir), "%s/users", d.dir);
	CHECK(chmod(users_dir, 0500) == 0);
	write_text_file(mode_file, "{\"mode\":\"ok\"}");
	send_token_req(watcher, 205U, ms_id, KL_ONLINE_USE_MAIL, serial0);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_SECRET);
	rseq = read_stat_int(stats_file, "issued_refresh_seq");
	(void)snprintf(expected_rt, sizeof(expected_rt), "rt-rotated-%d", rseq);
	/* On disk it still has the old token because save failed. */
	CHECK(read_vault_account(d.dir, ms_id, &disk_acct) == 0);
	CHECK(strcmp(disk_acct.secret, expected_rt) != 0);
	/* Restore write permission and refresh with expires_in=60 so next request triggers refresh with no_refresh, persisting the dirty token! */
	CHECK(chmod(users_dir, 0700) == 0);
	/* Trigger another refresh after clearing cache via a fresh short-lived token (using msp_id or waiting? Wait: ms_id was just renewed for rejection, so use a fresh seed? Even better: test save failure on msp_id where serial was NOT from rejection, and set expires_in=60 on the save-failed refresh so next rejected=0 call refreshes immediately!). */
	(void)close(watcher);
	daemon_stop(&d, SIGTERM);

	/* --- Sub-run 2: save failure + retry-save on next refresh (using expires_in=60 so cache immediately expires) --- */
	(void)snprintf(subdir, sizeof(subdir), "%s/run2", base);
	CHECK(mkdir(subdir, 0700) == 0);
	if (daemon_start(&d, daemon_bin, subdir, conf) != 0)
		return;
	CHECK(seed_one_account(d.dir, KL_ONLINE_SERVICE_MICROSOFT_WORK,
			       KL_ONLINE_USE_MAIL, "savefail@example.com", "rt-sf-0",
			       "openid profile User.Read Mail.ReadWrite", ms_id) == 0);
	watcher = connect_sock(d.sock);
	CHECK(watcher >= 0);
	(void)snprintf(users_dir, sizeof(users_dir), "%s/users", d.dir);
	CHECK(chmod(users_dir, 0500) == 0);
	write_text_file(mode_file, "{\"mode\":\"ok\",\"expires_in\":60}");
	send_token_req(watcher, 300U, ms_id, KL_ONLINE_USE_MAIL, 0U);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_SECRET);
	rseq = read_stat_int(stats_file, "issued_refresh_seq");
	(void)snprintf(expected_rt, sizeof(expected_rt), "rt-rotated-%d", rseq);
	CHECK(read_vault_account(d.dir, ms_id, &disk_acct) == 0 && strcmp(disk_acct.secret, "rt-sf-0") == 0);
	/* Now make users_dir writable and have stub return NO refresh_token; expires_in=60 <= 300 triggers refresh immediately and persists dirty expected_rt! */
	CHECK(chmod(users_dir, 0700) == 0);
	write_text_file(mode_file, "{\"mode\":\"no_refresh\",\"expires_in\":3600}");
	send_token_req(watcher, 301U, ms_id, KL_ONLINE_USE_MAIL, 0U);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_SECRET);
	CHECK(read_vault_account(d.dir, ms_id, &disk_acct) == 0 && strcmp(disk_acct.secret, expected_rt) == 0);
	(void)close(watcher);
	daemon_stop(&d, SIGTERM);

	/* --- Sub-run 3: SIGKILL immediately on receiving answer proves rotated refresh token was already saved on disk --- */
	(void)snprintf(subdir, sizeof(subdir), "%s/run3", base);
	CHECK(mkdir(subdir, 0700) == 0);
	if (daemon_start(&d, daemon_bin, subdir, conf) != 0)
		return;
	CHECK(seed_one_account(d.dir, KL_ONLINE_SERVICE_MICROSOFT_WORK,
			       KL_ONLINE_USE_MAIL, "killcheck@example.com", "rt-kill-0",
			       "openid profile User.Read Mail.ReadWrite", ms_id) == 0);
	watcher = connect_sock(d.sock);
	CHECK(watcher >= 0);
	write_text_file(mode_file, "{\"mode\":\"ok\"}");
	send_token_req(watcher, 310U, ms_id, KL_ONLINE_USE_MAIL, 0U);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_SECRET);
	/* Immediately SIGKILL daemon the instant answer arrives; disk must already hold the new refresh token. */
	daemon_stop(&d, SIGKILL);
	(void)close(watcher);
	rseq = read_stat_int(stats_file, "issued_refresh_seq");
	(void)snprintf(expected_rt, sizeof(expected_rt), "rt-rotated-%d", rseq);
	CHECK(read_vault_account(d.dir, ms_id, &disk_acct) == 0 && strcmp(disk_acct.secret, expected_rt) == 0);

	/* --- Sub-run 4: OAuth error rows end-to-end (429 hold, invalid_client, interaction_required+claims, invalid_grant+FORGET) --- */
	(void)snprintf(subdir, sizeof(subdir), "%s/run4", base);
	CHECK(mkdir(subdir, 0700) == 0);
	if (daemon_start(&d, daemon_bin, subdir, conf) != 0)
		return;
	CHECK(seed_one_account(d.dir, KL_ONLINE_SERVICE_MICROSOFT_WORK,
			       KL_ONLINE_USE_MAIL, "err1@example.com", "rt-err-1",
			       "openid profile offline_access User.Read Mail.ReadWrite", ms_id) == 0);
	CHECK(seed_one_account(d.dir, KL_ONLINE_SERVICE_MICROSOFT_PERSONAL,
			       KL_ONLINE_USE_MAIL, "err2@example.com", "rt-err-2",
			       "openid profile offline_access User.Read Mail.ReadWrite", msp_id) == 0);
	CHECK(seed_one_account(d.dir, KL_ONLINE_SERVICE_GOOGLE,
			       KL_ONLINE_USE_MAIL, "err3@example.com", "rt-err-3",
			       "openid email profile", g_id) == 0);
	watcher = connect_sock(d.sock);
	CHECK(watcher >= 0);
	send_list_req(watcher, 400U);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_ACCOUNTS);

	/* 429 with Retry-After: 30 -> SERVER (30), and immediate second call hits hold without hitting stub. */
	before = read_stat_int(stats_file, "count");
	write_text_file(mode_file, "{\"mode\":\"429\",\"retry_after\":30}");
	send_token_req(watcher, 401U, g_id, KL_ONLINE_USE_MAIL, 0U);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_END);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_SERVER);
	CHECK(number_of(f.body, f.length, ACP_TAG_RETRY_AFTER) == 30);
	CHECK(read_stat_int(stats_file, "count") == before + 1);
	send_token_req(watcher, 402U, g_id, KL_ONLINE_USE_MAIL, 0U);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_END);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_SERVER);
	CHECK(read_stat_int(stats_file, "count") == before + 1);

	/* interaction_required with claims -> SIGN_IN, CHANGED, refresh token KEPT, claims SAVED. */
	write_text_file(mode_file, "{\"mode\":\"interaction_required\",\"claims\":\"{\\\"id_token\\\":{\\\"acr\\\":true}}\"}");
	send_token_req(watcher, 403U, ms_id, KL_ONLINE_USE_MAIL, 0U);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_CHANGED);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_END);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_SIGN_IN);
	CHECK(text_of(f.body, f.length, ACP_TAG_DETAIL, detail, sizeof(detail)) && strcmp(detail, "AADSTS50076") == 0);
	CHECK(read_vault_account(d.dir, ms_id, &disk_acct) == 0);
	CHECK(disk_acct.state == KL_ONLINE_SIGN_IN);
	CHECK(strcmp(disk_acct.secret, "rt-err-1") == 0);
	CHECK(strcmp(disk_acct.claims, "{\"id_token\":{\"acr\":true}}") == 0);

	/* Re-list so watcher receives CHANGED again, then invalid_grant -> SIGN_IN, FORGET wipes refresh token. */
	send_list_req(watcher, 404U);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_ACCOUNTS);
	write_text_file(mode_file, "{\"mode\":\"invalid_grant\"}");
	send_token_req(watcher, 405U, msp_id, KL_ONLINE_USE_MAIL, 0U);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_CHANGED);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_END);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_SIGN_IN);
	CHECK(text_of(f.body, f.length, ACP_TAG_DETAIL, detail, sizeof(detail)) && strcmp(detail, "AADSTS50173") == 0);
	CHECK(read_vault_account(d.dir, msp_id, &disk_acct) == 0);
	CHECK(disk_acct.state == KL_ONLINE_SIGN_IN && disk_acct.secret[0] == '\0');
	(void)close(watcher);
	daemon_stop(&d, SIGTERM);

	/* --- Sub-run 5: deleting and replacing the user's file mid-refresh discards stale result --- */
	(void)snprintf(subdir, sizeof(subdir), "%s/run5", base);
	CHECK(mkdir(subdir, 0700) == 0);
	if (daemon_start(&d, daemon_bin, subdir, conf) != 0)
		return;
	CHECK(seed_one_account(d.dir, KL_ONLINE_SERVICE_MICROSOFT_WORK,
			       KL_ONLINE_USE_MAIL, "race@example.com", "rt-race-old",
			       "openid profile offline_access User.Read Mail.ReadWrite", ms_id) == 0);
	watcher = connect_sock(d.sock);
	CHECK(watcher >= 0);

	/* 5a: Remove user's file while refresh is in flight -> client gets GONE, file is not recreated. */
	write_text_file(mode_file, "{\"mode\":\"ok\",\"delay_ms\":350}");
	send_token_req(watcher, 500U, ms_id, KL_ONLINE_USE_MAIL, 0U);
	sleep_ms(100);
	(void)snprintf(user_file, sizeof(user_file), "%s/users/%lu", d.dir, (unsigned long)getuid());
	(void)snprintf(gone_file, sizeof(gone_file), "%s.gone", user_file);
	CHECK(rename(user_file, gone_file) == 0);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_END);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_GONE);
	CHECK(stat(user_file, &st) != 0 && errno == ENOENT);

	/* 5b: Replace user's file mid-refresh while in-flight worker returns invalid_grant -> stale invalid_grant discarded, retried with ok! */
	CHECK(seed_one_account(d.dir, KL_ONLINE_SERVICE_MICROSOFT_WORK,
			       KL_ONLINE_USE_MAIL, "race2@example.com", "rt-v1",
			       "openid profile offline_access User.Read Mail.ReadWrite", ms_id) == 0);
	write_text_file(mode_file, "{\"mode\":\"invalid_grant\",\"delay_ms\":350}");
	send_token_req(watcher, 501U, ms_id, KL_ONLINE_USE_MAIL, 0U);
	sleep_ms(100);
	/* Switch stub to ok for the retry, and update the user's file on disk so inode/mtime change. */
	write_text_file(mode_file, "{\"mode\":\"ok\"}");
	CHECK(rewrite_vault_refresh(d.dir, ms_id, "rt-v2-fresh") == 0);
	CHECK(read_frame(watcher, &f) == 0 && f.header.op == ACP_OP_SECRET);
	CHECK(read_vault_account(d.dir, ms_id, &disk_acct) == 0 && disk_acct.state == KL_ONLINE_OK);
	(void)close(watcher);
	daemon_stop(&d, SIGTERM);
}

#else /* AC_ORDER_WRAP */

/*
 * Direct store/refresh test built with a wrapped ac_vault_write so that we can
 * verify deterministically:
 *   1. Rotated refresh tokens are persisted BEFORE any byte of the SECRET
 *      answer is written to the client socket.
 *   2. Incrementing account->version while a refresh job is in flight causes
 *      the stale job result to be discarded and waiting clients to retry.
 *   3. Closing the worker job socket before JOB_RESULT finishes with OFFLINE.
 *   4. Exceeding the 64-entry waiting job queue returns SERVER (RETRY_AFTER 60).
 */

static int hook_client_peer = -1;
static int hook_called;
static int hook_client_was_silent;
static char hook_seen_secret[8193];
static int hook_vault_stale_countdown;
static int hook_reload_active;
static size_t hook_reload_count;
static struct ac_account hook_reload_accounts[AC_ACCOUNTS_MAX];

int
ac_vault_write(
	int directory,
	const unsigned char key[32],
	struct ac_user *user,
	int create)
{
	struct pollfd pfd;

	(void)directory;
	(void)key;
	(void)create;
	hook_called++;
	hook_seen_secret[0] = '\0';
	if (user->account_count > 0U)
		(void)snprintf(hook_seen_secret, sizeof(hook_seen_secret), "%s", user->accounts[0].secret);
	if (hook_client_peer >= 0) {
		pfd.fd = hook_client_peer;
		pfd.events = POLLIN;
		pfd.revents = 0;
		hook_client_was_silent = poll(&pfd, 1, 0) == 0 ? 1 : 0;
	}
	return 0;
}

int
ac_vault_read(
	int directory,
	const unsigned char key[32],
	uid_t uid,
	const char *login,
	struct ac_user *user)
{
	(void)directory;
	(void)key;
	memset(user, 0, sizeof(*user));
	user->uid = uid;
	(void)snprintf(user->login, sizeof(user->login), "%s", login);
	if (hook_reload_active != 0) {
		hook_reload_active = 0;
		user->accounts = calloc(AC_ACCOUNTS_MAX, sizeof(*user->accounts));
		if (user->accounts == NULL)
			return ENOMEM;
		if (hook_reload_count > 0U)
			memcpy(user->accounts, hook_reload_accounts, hook_reload_count * sizeof(*user->accounts));
		user->account_count = hook_reload_count;
	}
	return 0;
}

int
ac_vault_same(
	int directory,
	const struct ac_user *user)
{
	(void)directory;
	(void)user;
	if (hook_vault_stale_countdown > 0) {
		hook_vault_stale_countdown--;
		if (hook_vault_stale_countdown == 0)
			return ESTALE;
	}
	return 0;
}

/* Receives one worker job fd sent by ac_job_send over the DGRAM channel (with timeout). */
static int
recv_job_fd_timeout(
	int channel,
	int timeout_ms)
{
	union {
		struct cmsghdr hdr;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	unsigned char data[16];
	struct pollfd pfd;
	struct cmsghdr *cmsg;
	struct msghdr msg;
	struct iovec iov;
	ssize_t n;
	int fd;

	pfd.fd = channel;
	pfd.events = POLLIN;
	pfd.revents = 0;
	if (poll(&pfd, 1, timeout_ms) <= 0)
		return -1;
	memset(&msg, 0, sizeof(msg));
	memset(&control, 0, sizeof(control));
	iov.iov_base = data;
	iov.iov_len = sizeof(data);
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control.space;
	msg.msg_controllen = sizeof(control.space);
	n = recvmsg(channel, &msg, 0);
	if (n != 8)
		return -1;
	cmsg = CMSG_FIRSTHDR(&msg);
	if (cmsg == NULL || cmsg->cmsg_type != SCM_RIGHTS)
		return -1;
	memcpy(&fd, CMSG_DATA(cmsg), sizeof(int));
	return fd;
}

static int
recv_job_fd(
	int channel)
{
	return recv_job_fd_timeout(channel, 5000);
}

static void
pump_store_jobs(
	struct ac_store *store)
{
	struct pollfd watched[AC_JOBS_MAX];
	size_t count;
	unsigned rounds;

	/* Header and body take two read rounds in job_read_in. */
	for (rounds = 0U; rounds < 8U; rounds++) {
		count = ac_refresh_poll_fill(store, watched, AC_JOBS_MAX);
		if (count == 0U)
			return;
		if (poll(watched, (nfds_t)count, 100) <= 0)
			return;
		ac_refresh_poll_handle(store, watched, count);
	}
}

static void
send_job_ok(
	int worker_fd,
	const char *access,
	const char *refresh)
{
	struct acp_writer w;
	unsigned char buf[1024];
	size_t len;

	acp_begin(&w, buf, sizeof(buf), ACP_OP_JOB_RESULT, 1U);
	acp_put_u32(&w, ACP_TAG_RESULT, KL_ONLINE_OK);
	acp_put_bytes(&w, ACP_TAG_SECRET, access, strlen(access));
	acp_put_u32(&w, ACP_TAG_VALID, 3600U);
	if (refresh != NULL)
		acp_put_text(&w, ACP_TAG_REFRESH, refresh);
	len = acp_end(&w);
	CHECK(len != 0U && send_all_fd(worker_fd, buf, len) == 0);
}

static void
send_job_invalid_grant(
	int worker_fd)
{
	struct acp_writer w;
	unsigned char buf[256];
	size_t len;

	acp_begin(&w, buf, sizeof(buf), ACP_OP_JOB_RESULT, 1U);
	acp_put_u32(&w, ACP_TAG_RESULT, KL_ONLINE_SIGN_IN);
	acp_put_u32(&w, ACP_TAG_FORGET, 1U);
	len = acp_end(&w);
	CHECK(len != 0U && send_all_fd(worker_fd, buf, len) == 0);
}

static void
run_order_tests(
	void)
{
	static struct ac_store store;
	static unsigned char key[32];
	struct ac_live *live;
	struct ac_account *acct;
	struct frame f;
	struct frame job_req;
	char id[33];
	char id_extra[33];
	int channel[2];
	int client_pair[2];
	int worker_fd;
	int worker_fds[8];
	unsigned i;
	size_t wcount;
	struct ac_live *extra_live;
	struct passwd *pw;
	uid_t uid;
	uid_t quids[5];
	unsigned nq;
	unsigned u;
	unsigned j;
	unsigned k;
	int dup;
	int pair[2];

	memset(&store, 0, sizeof(store));
	memset(key, 0x33, sizeof(key));
	for (i = 0U; i < AC_CONNECTIONS_MAX; i++)
		store.connections[i].descriptor = -1;
	CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, channel) == 0);
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, client_pair) == 0);
	store.channel = channel[0];
	store.key = key;
	store.serial = 500U;
	uid = getuid();
	store.connections[0].descriptor = client_pair[0];
	store.connections[0].uid = uid;

	CHECK(ac_live_get(&store, uid, &live) == 0);
	CHECK(ac_account_add(&live->user, &acct) == 0);
	acct->service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	acct->uses = KL_ONLINE_USE_MAIL;
	acct->state = KL_ONLINE_OK;
	(void)snprintf(acct->secret, sizeof(acct->secret), "rt-orig");
	(void)snprintf(acct->scopes, sizeof(acct->scopes), "openid offline_access");
	memcpy(id, acct->id, sizeof(id));

	/* 1. Save BEFORE answer: ac_vault_write runs while client_pair[1] still has 0 bytes ready. */
	hook_client_peer = client_pair[1];
	hook_called = 0;
	hook_client_was_silent = 0;
	op_token_serve(&store, &store.connections[0], 10U, id, KL_ONLINE_USE_MAIL, 0U);
	worker_fd = recv_job_fd(channel[1]);
	CHECK(worker_fd >= 0);
	CHECK(read_frame(worker_fd, &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	send_job_ok(worker_fd, "at-first", "rt-saved-first");
	(void)close(worker_fd);
	pump_store_jobs(&store);
	CHECK(hook_called == 1);
	CHECK(hook_client_was_silent == 1);
	CHECK(strcmp(hook_seen_secret, "rt-saved-first") == 0);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 10U);

	/* 2. Account version increment mid-refresh discards stale invalid_grant & stale rotated token and retries! */
	ac_token_clear(&live->tokens[0]);
	hook_called = 0;
	op_token_serve(&store, &store.connections[0], 11U, id, KL_ONLINE_USE_MAIL, 0U);
	worker_fd = recv_job_fd(channel[1]);
	CHECK(worker_fd >= 0);
	CHECK(read_frame(worker_fd, &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	/* Simulate sign-in / use change incrementing account->version while refresh is in flight. */
	live->user.accounts[0].version++;
	send_job_invalid_grant(worker_fd);
	(void)close(worker_fd);
	pump_store_jobs(&store);
	/* Stale invalid_grant must be discarded: account stays OK, secret untouched, retry job launched! */
	CHECK(hook_called == 0);
	CHECK(live->user.accounts[0].state == KL_ONLINE_OK);
	CHECK(strcmp(live->user.accounts[0].secret, "rt-saved-first") == 0);
	worker_fd = recv_job_fd(channel[1]);
	CHECK(worker_fd >= 0);
	CHECK(read_frame(worker_fd, &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	send_job_ok(worker_fd, "at-retried", "rt-after-retry");
	(void)close(worker_fd);
	pump_store_jobs(&store);
	CHECK(hook_called == 1 && strcmp(hook_seen_secret, "rt-after-retry") == 0);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 11U);

	/* 3. Worker socket closing before JOB_RESULT ends with OFFLINE. */
	ac_token_clear(&live->tokens[0]);
	op_token_serve(&store, &store.connections[0], 12U, id, KL_ONLINE_USE_MAIL, 0U);
	worker_fd = recv_job_fd(channel[1]);
	CHECK(worker_fd >= 0);
	(void)close(worker_fd);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 12U);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_OFFLINE);
	live->holds[0].result = 0U;

	/* 4. Waiting job queue cap of 64: fill 8 running slots across 5 real passwd uids, queue 64 more, 65th gets SERVER (60). */
	ac_refresh_shutdown(&store);
	ac_live_drop(&store, uid);
	nq = 0U;
	setpwent();
	while (nq < 5U && (pw = getpwent()) != NULL) {
		dup = 0;
		for (u = 0U; u < nq; u++) {
			if (quids[u] == pw->pw_uid)
				dup = 1;
		}
		if (dup != 0)
			continue;
		quids[nq] = pw->pw_uid;
		nq++;
	}
	endpwent();
	CHECK(nq == 5U);

	wcount = 0U;
	for (i = 0U; i < nq; i++) {
		CHECK(ac_live_get(&store, quids[i], &extra_live) == 0);
		CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
		store.connections[1U + i].descriptor = pair[0];
		store.connections[1U + i].uid = quids[i];
		for (j = 0U; j < 15U; j++) {
			CHECK(ac_account_add(&extra_live->user, &acct) == 0);
			acct->service = KL_ONLINE_SERVICE_GOOGLE;
			acct->uses = KL_ONLINE_USE_MAIL;
			acct->state = KL_ONLINE_OK;
			(void)snprintf(acct->secret, sizeof(acct->secret), "rt-q-%u-%u", i, j);
			memcpy(id_extra, acct->id, sizeof(id_extra));
			ac_refresh_request(&store, &store.connections[1U + i], 100U + j, extra_live, j, KL_ONLINE_USE_MAIL, 0U, 0);
			if (wcount < 8U && i < 2U && j < 4U) {
				worker_fds[wcount] = recv_job_fd(channel[1]);
				CHECK(worker_fds[wcount] >= 0);
				wcount++;
			}
		}
		/* On the 5th user (index 4), accounts 0..11 filled queued slots 53..64; accounts 12..14 must get SERVER (60)! */
		if (i == 4U) {
			for (k = 12U; k < 15U; k++) {
				CHECK(read_frame(pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 100U + k);
				CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_SERVER);
				CHECK(number_of(f.body, f.length, ACP_TAG_RETRY_AFTER) == 60);
			}
		}
		(void)close(pair[1]);
	}
	CHECK(wcount == 8U);
	for (i = 0U; i < wcount; i++)
		(void)close(worker_fds[i]);
	ac_refresh_shutdown(&store);
	for (i = 0U; i < 6U; i++) {
		if (store.connections[i].descriptor >= 0) {
			(void)close(store.connections[i].descriptor);
			store.connections[i].descriptor = -1;
		}
	}
	for (i = 0U; i < nq; i++)
		ac_live_drop(&store, quids[i]);
	(void)close(client_pair[1]);
	(void)close(channel[0]);
	(void)close(channel[1]);
}

static void
send_job_password_ok(
	int worker_fd,
	const char *password,
	const char *user)
{
	struct acp_writer w;
	unsigned char buf[1024];
	size_t len;

	/* Encodes a successful password verification result from a worker. */
	acp_begin(&w, buf, sizeof(buf), ACP_OP_JOB_RESULT, 1U);
	acp_put_u32(&w, ACP_TAG_RESULT, KL_ONLINE_OK);
	acp_put_bytes(&w, ACP_TAG_SECRET, password, strlen(password));
	acp_put_text(&w, ACP_TAG_USER, user);
	len = acp_end(&w);
	CHECK(len != 0U && send_all_fd(worker_fd, buf, len) == 0);
}

static void
run_op_frame(
	struct ac_store *store,
	struct ac_connection *connection,
	struct acp_writer *writer,
	unsigned char *buffer)
{
	struct acp_header header;
	size_t length;

	/* Validates the constructed client frame and executes it against store. */
	length = acp_end(writer);
	CHECK(length >= ACP_HEADER_SIZE);
	CHECK(acp_header_read(buffer, &header) == 0);
	CHECK(acp_check(header.op, buffer + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE) == 0);
	op_run(store, connection, &header, buffer + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE);
}

static void
run_op_token(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const char *id,
	uint32_t use,
	uint64_t rejected)
{
	struct acp_writer writer;
	unsigned char buf[512];

	/* Dispatches a TOKEN request directly into op_run. */
	acp_begin(&writer, buf, sizeof(buf), ACP_OP_TOKEN, request);
	acp_put_text(&writer, ACP_TAG_ID, id);
	acp_put_u32(&writer, ACP_TAG_USES, use);
	if (rejected != 0U)
		acp_put_u64(&writer, ACP_TAG_SERIAL, rejected);
	run_op_frame(store, connection, &writer, buf);
}

static void
run_op_set_uses(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const char *id,
	uint32_t uses)
{
	struct acp_writer writer;
	unsigned char buf[512];

	/* Dispatches a SET_USES request directly into op_run. */
	acp_begin(&writer, buf, sizeof(buf), ACP_OP_SET_USES, request);
	acp_put_text(&writer, ACP_TAG_ID, id);
	acp_put_u32(&writer, ACP_TAG_USES, uses);
	run_op_frame(store, connection, &writer, buf);
}

static void
run_op_remove(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const char *id)
{
	struct acp_writer writer;
	unsigned char buf[512];

	/* Dispatches a REMOVE request directly into op_run. */
	acp_begin(&writer, buf, sizeof(buf), ACP_OP_REMOVE, request);
	acp_put_text(&writer, ACP_TAG_ID, id);
	run_op_frame(store, connection, &writer, buf);
}

static void
run_op_apple_sign_in(
	struct ac_store *store,
	struct ac_connection *connection,
	uint32_t request,
	const char *target_id,
	uint32_t uses,
	const char *address,
	const char *password)
{
	struct acp_writer writer;
	unsigned char buf[1024];

	/* Dispatches an Apple password SIGN_IN request directly into op_run. */
	acp_begin(&writer, buf, sizeof(buf), ACP_OP_SIGN_IN, request);
	acp_put_u32(&writer, ACP_TAG_SERVICE, KL_ONLINE_SERVICE_APPLE);
	acp_put_u32(&writer, ACP_TAG_USES, uses);
	if (target_id != NULL)
		acp_put_text(&writer, ACP_TAG_ID, target_id);
	if (address != NULL)
		acp_put_text(&writer, ACP_TAG_ADDRESS, address);
	acp_put_bytes(&writer, ACP_TAG_SECRET, password, strlen(password));
	run_op_frame(store, connection, &writer, buf);
}

static void
setup_queue_store(
	struct ac_store *store,
	unsigned char key[32],
	int channel[2],
	int client_pair[2],
	uid_t uid,
	struct ac_live **live)
{
	unsigned i;

	/* Initializes an isolated in-memory store with one connected client. */
	hook_client_peer = -1;
	hook_vault_stale_countdown = 0;
	hook_reload_active = 0;
	hook_reload_count = 0U;
	memset(store, 0, sizeof(*store));
	memset(key, 0x44, 32U);
	for (i = 0U; i < AC_CONNECTIONS_MAX; i++)
		store->connections[i].descriptor = -1;
	CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, channel) == 0);
	CHECK(fcntl(channel[0], F_SETFL, O_NONBLOCK) == 0);
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, client_pair) == 0);
	store->channel = channel[0];
	store->key = key;
	store->serial = 1000U;
	store->connections[0].descriptor = client_pair[0];
	store->connections[0].uid = uid;
	CHECK(ac_live_get(store, uid, live) == 0);
}

static void
teardown_queue_store(
	struct ac_store *store,
	int channel[2],
	int client_pair[2],
	uid_t uid)
{
	unsigned i;

	/* Releases jobs, user states, connection buffers and sockets. */
	ac_refresh_shutdown(store);
	ac_live_drop(store, uid);
	for (i = 0U; i < AC_CONNECTIONS_MAX; i++) {
		if (store->connections[i].output != NULL) {
			free(store->connections[i].output);
			store->connections[i].output = NULL;
		}
		if (store->connections[i].descriptor >= 0) {
			(void)close(store->connections[i].descriptor);
			store->connections[i].descriptor = -1;
		}
	}
	(void)close(client_pair[1]);
	(void)close(channel[0]);
	(void)close(channel[1]);
	hook_vault_stale_countdown = 0;
	hook_reload_active = 0;
	hook_reload_count = 0U;
}

static void
add_oauth_account(
	struct ac_live *live,
	uint32_t uses,
	const char *secret,
	char out_id[33])
{
	struct ac_account *acct;

	/* Adds one Microsoft Work account ready for OAuth refresh tests. */
	CHECK(ac_account_add(&live->user, &acct) == 0);
	acct->service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	acct->uses = uses;
	acct->state = KL_ONLINE_OK;
	(void)snprintf(acct->secret, sizeof(acct->secret), "%s", secret);
	(void)snprintf(acct->scopes, sizeof(acct->scopes), "openid offline_access Mail.ReadWrite Calendars.ReadWrite");
	memcpy(out_id, acct->id, 33U);
}

static void
add_apple_account(
	struct ac_live *live,
	uint32_t uses,
	const char *address,
	const char *password,
	char out_id[33])
{
	struct ac_account *acct;

	/* Adds one Apple password account ready for password check and sign-in tests. */
	CHECK(ac_account_add(&live->user, &acct) == 0);
	acct->service = KL_ONLINE_SERVICE_APPLE;
	acct->uses = uses;
	acct->state = KL_ONLINE_OK;
	(void)snprintf(acct->subject, sizeof(acct->subject), "%s", address);
	(void)snprintf(acct->address, sizeof(acct->address), "%s", address);
	(void)snprintf(acct->name, sizeof(acct->name), "%s", address);
	(void)snprintf(acct->user, sizeof(acct->user), "%s", address);
	(void)snprintf(acct->secret, sizeof(acct->secret), "%s", password);
	memcpy(out_id, acct->id, 33U);
}

/* Verifies queue relaunch when 2 queued OAuth jobs become stale via SET_USES. */
static void
test_relaunch_two_stale_oauth(
	void)
{
	static struct ac_store store;
	static unsigned char key[32];
	struct ac_live *live;
	struct frame f;
	struct frame job_req;
	char ids[6][33];
	char secret_buf[64];
	char refresh_buf[64];
	int channel[2];
	int client_pair[2];
	int wfd[6];
	uid_t uid;
	unsigned i;

	uid = getuid();
	setup_queue_store(&store, key, channel, client_pair, uid, &live);
	for (i = 0U; i < 6U; i++) {
		(void)snprintf(secret_buf, sizeof(secret_buf), "rt-two-%u", i);
		add_oauth_account(live, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR, secret_buf, ids[i]);
	}

	/* Starts 4 running refresh jobs and queues 2 more for the same user. */
	for (i = 0U; i < 6U; i++)
		run_op_token(&store, &store.connections[0], 1U + i, ids[i], KL_ONLINE_USE_MAIL, 0U);
	for (i = 0U; i < 4U; i++) {
		wfd[i] = recv_job_fd(channel[1]);
		CHECK(wfd[i] >= 0);
		CHECK(read_frame(wfd[i], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	}
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Reduces uses on both queued accounts so both queued jobs have stale versions. */
	for (i = 4U; i < 6U; i++) {
		run_op_set_uses(&store, &store.connections[0], 100U + i, ids[i], KL_ONLINE_USE_MAIL);
		CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 100U + i);
		CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	}

	/* Completing worker 0 retries both stale queued jobs and launches account 4 into slot 4. */
	send_job_ok(wfd[0], "at-two-0", NULL);
	(void)close(wfd[0]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 1U);
	wfd[4] = recv_job_fd(channel[1]);
	CHECK(wfd[4] >= 0);
	CHECK(read_frame(wfd[4], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	CHECK(text_of(job_req.body, job_req.length, ACP_TAG_REFRESH, refresh_buf, sizeof(refresh_buf)));
	CHECK(strcmp(refresh_buf, "rt-two-4") == 0);
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Completing worker 1 launches account 5 next in FIFO order. */
	send_job_ok(wfd[1], "at-two-1", NULL);
	(void)close(wfd[1]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 2U);
	wfd[5] = recv_job_fd(channel[1]);
	CHECK(wfd[5] >= 0);
	CHECK(read_frame(wfd[5], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	CHECK(text_of(job_req.body, job_req.length, ACP_TAG_REFRESH, refresh_buf, sizeof(refresh_buf)));
	CHECK(strcmp(refresh_buf, "rt-two-5") == 0);
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Completes the remaining four workers and verifies every client reply. */
	for (i = 2U; i < 6U; i++) {
		(void)snprintf(secret_buf, sizeof(secret_buf), "at-two-%u", i);
		send_job_ok(wfd[i], secret_buf, NULL);
		(void)close(wfd[i]);
		pump_store_jobs(&store);
		CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 1U + i);
	}
	teardown_queue_store(&store, channel, client_pair, uid);
}

/* Verifies queue relaunch when 4 queued OAuth jobs become stale (with a mix of retry and USE_OFF). */
static void
test_relaunch_many_stale_oauth(
	void)
{
	static struct ac_store store;
	static unsigned char key[32];
	struct ac_live *live;
	struct frame f;
	struct frame job_req;
	char ids[8][33];
	char secret_buf[64];
	char refresh_buf[64];
	int channel[2];
	int client_pair[2];
	int wfd[7];
	uid_t uid;
	unsigned i;

	uid = getuid();
	setup_queue_store(&store, key, channel, client_pair, uid, &live);
	for (i = 0U; i < 8U; i++) {
		(void)snprintf(secret_buf, sizeof(secret_buf), "rt-many-%u", i);
		add_oauth_account(live, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR, secret_buf, ids[i]);
	}

	/* Starts 4 running jobs and queues 4 more (accounts 4, 5, 6, 7). */
	for (i = 0U; i < 8U; i++)
		run_op_token(&store, &store.connections[0], 1U + i, ids[i], KL_ONLINE_USE_MAIL, 0U);
	for (i = 0U; i < 4U; i++) {
		wfd[i] = recv_job_fd(channel[1]);
		CHECK(wfd[i] >= 0);
		CHECK(read_frame(wfd[i], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	}
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Keeps MAIL on 4, 6, 7 and disables MAIL on 5 so all 4 queued jobs become stale. */
	run_op_set_uses(&store, &store.connections[0], 104U, ids[4], KL_ONLINE_USE_MAIL);
	run_op_set_uses(&store, &store.connections[0], 105U, ids[5], KL_ONLINE_USE_CALENDAR);
	run_op_set_uses(&store, &store.connections[0], 106U, ids[6], KL_ONLINE_USE_MAIL);
	run_op_set_uses(&store, &store.connections[0], 107U, ids[7], KL_ONLINE_USE_MAIL);
	for (i = 4U; i < 8U; i++) {
		CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 100U + i);
		CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	}

	/* Worker 0 finishes: account 5 immediately gets USE_OFF, account 4 launches in FIFO order. */
	send_job_ok(wfd[0], "at-many-0", NULL);
	(void)close(wfd[0]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 1U);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 6U);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_USE_OFF);
	wfd[4] = recv_job_fd(channel[1]);
	CHECK(wfd[4] >= 0);
	CHECK(read_frame(wfd[4], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	CHECK(text_of(job_req.body, job_req.length, ACP_TAG_REFRESH, refresh_buf, sizeof(refresh_buf)));
	CHECK(strcmp(refresh_buf, "rt-many-4") == 0);
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Worker 1 finishes -> account 6 launches next. */
	send_job_ok(wfd[1], "at-many-1", NULL);
	(void)close(wfd[1]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 2U);
	wfd[5] = recv_job_fd(channel[1]);
	CHECK(wfd[5] >= 0);
	CHECK(read_frame(wfd[5], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	CHECK(text_of(job_req.body, job_req.length, ACP_TAG_REFRESH, refresh_buf, sizeof(refresh_buf)));
	CHECK(strcmp(refresh_buf, "rt-many-6") == 0);
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Worker 2 finishes -> account 7 launches next. */
	send_job_ok(wfd[2], "at-many-2", NULL);
	(void)close(wfd[2]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 3U);
	wfd[6] = recv_job_fd(channel[1]);
	CHECK(wfd[6] >= 0);
	CHECK(read_frame(wfd[6], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	CHECK(text_of(job_req.body, job_req.length, ACP_TAG_REFRESH, refresh_buf, sizeof(refresh_buf)));
	CHECK(strcmp(refresh_buf, "rt-many-7") == 0);
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Completes remaining workers 3 (req 4), 4 (req 5), 5 (req 7), 6 (req 8). */
	send_job_ok(wfd[3], "at-many-3", NULL);
	(void)close(wfd[3]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 4U);

	send_job_ok(wfd[4], "at-many-4", NULL);
	(void)close(wfd[4]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 5U);

	send_job_ok(wfd[5], "at-many-6", NULL);
	(void)close(wfd[5]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 7U);

	send_job_ok(wfd[6], "at-many-7", NULL);
	(void)close(wfd[6]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 8U);

	teardown_queue_store(&store, channel, client_pair, uid);
}

/* Verifies REMOVE on a running account triggering launch_queued with 2 stale queued jobs. */
static void
test_relaunch_remove(
	void)
{
	static struct ac_store store;
	static unsigned char key[32];
	struct ac_live *live;
	struct frame f;
	struct frame job_req;
	char ids[6][33];
	char secret_buf[64];
	char refresh_buf[64];
	int channel[2];
	int client_pair[2];
	int wfd[6];
	uid_t uid;
	unsigned i;

	uid = getuid();
	setup_queue_store(&store, key, channel, client_pair, uid, &live);
	for (i = 0U; i < 6U; i++) {
		(void)snprintf(secret_buf, sizeof(secret_buf), "rt-rem-%u", i);
		add_oauth_account(live, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR, secret_buf, ids[i]);
	}

	/* Starts 4 running jobs and queues 2 more. */
	for (i = 0U; i < 6U; i++)
		run_op_token(&store, &store.connections[0], 1U + i, ids[i], KL_ONLINE_USE_MAIL, 0U);
	for (i = 0U; i < 4U; i++) {
		wfd[i] = recv_job_fd(channel[1]);
		CHECK(wfd[i] >= 0);
		CHECK(read_frame(wfd[i], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	}
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Marks both queued jobs stale via SET_USES. */
	for (i = 4U; i < 6U; i++) {
		run_op_set_uses(&store, &store.connections[0], 100U + i, ids[i], KL_ONLINE_USE_MAIL);
		CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 100U + i);
		CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	}

	/* Removing running account 0 answers req 1 with GONE and triggers launch_queued. */
	run_op_remove(&store, &store.connections[0], 200U, ids[0]);
	(void)close(wfd[0]);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 1U);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_GONE);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 200U);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_OK);

	/* Account 4 launches into the freed slot while account 5 waits. */
	wfd[4] = recv_job_fd(channel[1]);
	CHECK(wfd[4] >= 0);
	CHECK(read_frame(wfd[4], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	CHECK(text_of(job_req.body, job_req.length, ACP_TAG_REFRESH, refresh_buf, sizeof(refresh_buf)));
	CHECK(strcmp(refresh_buf, "rt-rem-4") == 0);
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Completing worker 1 launches account 5 next. */
	send_job_ok(wfd[1], "at-rem-1", NULL);
	(void)close(wfd[1]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 2U);
	wfd[5] = recv_job_fd(channel[1]);
	CHECK(wfd[5] >= 0);
	CHECK(read_frame(wfd[5], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	CHECK(text_of(job_req.body, job_req.length, ACP_TAG_REFRESH, refresh_buf, sizeof(refresh_buf)));
	CHECK(strcmp(refresh_buf, "rt-rem-5") == 0);
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Completes remaining workers 2, 3, 4, 5. */
	for (i = 2U; i < 6U; i++) {
		(void)snprintf(secret_buf, sizeof(secret_buf), "at-rem-%u", i);
		send_job_ok(wfd[i], secret_buf, NULL);
		(void)close(wfd[i]);
		pump_store_jobs(&store);
		CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 1U + i);
	}
	teardown_queue_store(&store, channel, client_pair, uid);
}

/* Verifies generation reload during launch_queued when a queued account was removed from the file. */
static void
test_relaunch_reload_removed(
	void)
{
	static struct ac_store store;
	static unsigned char key[32];
	struct ac_live *live;
	struct frame f;
	struct frame job_req;
	char ids[7][33];
	char secret_buf[64];
	char refresh_buf[64];
	int channel[2];
	int client_pair[2];
	int wfd[6];
	uid_t uid;
	unsigned i;
	size_t dst;

	uid = getuid();
	setup_queue_store(&store, key, channel, client_pair, uid, &live);
	for (i = 0U; i < 7U; i++) {
		(void)snprintf(secret_buf, sizeof(secret_buf), "rt-gen-%u", i);
		add_oauth_account(live, KL_ONLINE_USE_MAIL, secret_buf, ids[i]);
	}

	/* Starts 4 running jobs and queues 3 more (accounts 4, 5, 6). */
	for (i = 0U; i < 7U; i++)
		run_op_token(&store, &store.connections[0], 1U + i, ids[i], KL_ONLINE_USE_MAIL, 0U);
	for (i = 0U; i < 4U; i++) {
		wfd[i] = recv_job_fd(channel[1]);
		CHECK(wfd[i] >= 0);
		CHECK(read_frame(wfd[i], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	}
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Prepares a reloaded account list missing account 5, triggered on job_launch for account 4. */
	dst = 0U;
	for (i = 0U; i < 7U; i++) {
		if (i == 5U)
			continue;
		hook_reload_accounts[dst] = live->user.accounts[i];
		dst++;
	}
	hook_reload_count = dst;
	hook_reload_active = 1;
	hook_vault_stale_countdown = 2;

	/* Worker 0 completes on the first ac_vault_same check; launch_queued reloads on the second. */
	send_job_ok(wfd[0], "at-gen-0", NULL);
	(void)close(wfd[0]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 1U);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 6U);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_GONE);

	/* Account 4's fresh retry launches into slot 4 while account 6's fresh retry waits. */
	wfd[4] = recv_job_fd(channel[1]);
	CHECK(wfd[4] >= 0);
	CHECK(read_frame(wfd[4], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	CHECK(text_of(job_req.body, job_req.length, ACP_TAG_REFRESH, refresh_buf, sizeof(refresh_buf)));
	CHECK(strcmp(refresh_buf, "rt-gen-4") == 0);
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Completing account 4 (new generation) succeeds and launches account 6 (new generation). */
	send_job_ok(wfd[4], "at-gen-4", NULL);
	(void)close(wfd[4]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 5U);

	wfd[5] = recv_job_fd(channel[1]);
	CHECK(wfd[5] >= 0);
	CHECK(read_frame(wfd[5], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	CHECK(text_of(job_req.body, job_req.length, ACP_TAG_REFRESH, refresh_buf, sizeof(refresh_buf)));
	CHECK(strcmp(refresh_buf, "rt-gen-6") == 0);
	send_job_ok(wfd[5], "at-gen-6", NULL);
	(void)close(wfd[5]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 7U);

	for (i = 1U; i < 4U; i++)
		(void)close(wfd[i]);
	teardown_queue_store(&store, channel, client_pair, uid);
}

/* Verifies Apple re-sign-in finishing and bumping version while queued jobs are stale. */
static void
test_relaunch_apple_resignin(
	void)
{
	static struct ac_store store;
	static unsigned char key[32];
	struct ac_live *live;
	struct frame f;
	struct frame job_req;
	char ids[5][33];
	char secret_buf[64];
	char text_buf[128];
	uint64_t apple_serial;
	int channel[2];
	int client_pair[2];
	int wfd[5];
	uid_t uid;
	unsigned i;

	uid = getuid();
	setup_queue_store(&store, key, channel, client_pair, uid, &live);
	for (i = 0U; i < 3U; i++) {
		(void)snprintf(secret_buf, sizeof(secret_buf), "rt-rs-%u", i);
		add_oauth_account(live, KL_ONLINE_USE_MAIL, secret_buf, ids[i]);
	}
	add_apple_account(live, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR,
			  "apple-rs@example.com", "old-apple-pw", ids[3]);
	add_oauth_account(live, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR, "rt-rs-4", ids[4]);

	/* Obtains the Apple account's initial password serial. */
	run_op_token(&store, &store.connections[0], 50U, ids[3], KL_ONLINE_USE_MAIL, 0U);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 50U);
	apple_serial = (uint64_t)number_of(f.body, f.length, ACP_TAG_SERIAL);
	CHECK(apple_serial != 0U);

	/* Fills all 4 running slots: 3 OAuth refreshes and 1 Apple re-sign-in for account 3. */
	for (i = 0U; i < 3U; i++)
		run_op_token(&store, &store.connections[0], 1U + i, ids[i], KL_ONLINE_USE_MAIL, 0U);
	run_op_apple_sign_in(&store, &store.connections[0], 10U, ids[3],
			     KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR,
			     "apple-rs@example.com", "new-apple-pw");
	for (i = 0U; i < 4U; i++) {
		wfd[i] = recv_job_fd(channel[1]);
		CHECK(wfd[i] >= 0);
		CHECK(read_frame(wfd[i], &job_req) == 0);
	}
	CHECK(job_req.header.op == ACP_OP_JOB_PASSWORD);

	/* Queues OAuth refresh on account 4 and rejected-password check on Apple account 3. */
	run_op_token(&store, &store.connections[0], 5U, ids[4], KL_ONLINE_USE_MAIL, 0U);
	run_op_token(&store, &store.connections[0], 6U, ids[3], KL_ONLINE_USE_MAIL, apple_serial);
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Makes queued OAuth job 4 stale via SET_USES before re-sign-in finishes. */
	run_op_set_uses(&store, &store.connections[0], 104U, ids[4], KL_ONLINE_USE_MAIL);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 104U);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_OK);

	/* Re-sign-in completes, bumping account 3's version and clearing its old serial. */
	send_job_password_ok(wfd[3], "new-apple-pw", "apple-rs@example.com");
	(void)close(wfd[3]);
	pump_store_jobs(&store);

	/* Sign-in ends OK, stale Apple check retries and immediately serves the new password. */
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 10U);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	CHECK(text_of(f.body, f.length, ACP_TAG_ID, text_buf, sizeof(text_buf)) && strcmp(text_buf, ids[3]) == 0);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 6U);
	CHECK(number_of(f.body, f.length, ACP_TAG_PASSWORD) == 1);
	CHECK(text_of(f.body, f.length, ACP_TAG_SECRET, text_buf, sizeof(text_buf)) && strcmp(text_buf, "new-apple-pw") == 0);

	/* Account 4's retried refresh launches into the freed slot 4. */
	wfd[4] = recv_job_fd(channel[1]);
	CHECK(wfd[4] >= 0);
	CHECK(read_frame(wfd[4], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	CHECK(text_of(job_req.body, job_req.length, ACP_TAG_REFRESH, text_buf, sizeof(text_buf)));
	CHECK(strcmp(text_buf, "rt-rs-4") == 0);
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Completes remaining OAuth workers 0, 1, 2 and 4. */
	for (i = 0U; i < 3U; i++) {
		(void)snprintf(secret_buf, sizeof(secret_buf), "at-rs-%u", i);
		send_job_ok(wfd[i], secret_buf, NULL);
		(void)close(wfd[i]);
		pump_store_jobs(&store);
		CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 1U + i);
	}
	send_job_ok(wfd[4], "at-rs-4", NULL);
	(void)close(wfd[4]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 5U);

	teardown_queue_store(&store, channel, client_pair, uid);
}

/* Verifies queue relaunch when 2 queued Apple password check jobs become stale via SET_USES. */
static void
test_relaunch_apple_check(
	void)
{
	static struct ac_store store;
	static unsigned char key[32];
	struct ac_live *live;
	struct frame f;
	struct frame job_req;
	char ids[6][33];
	char addr_buf[64];
	char pass_buf[64];
	char seen_addr[128];
	uint64_t serials[6];
	int channel[2];
	int client_pair[2];
	int wfd[6];
	uid_t uid;
	unsigned i;

	uid = getuid();
	setup_queue_store(&store, key, channel, client_pair, uid, &live);
	for (i = 0U; i < 6U; i++) {
		(void)snprintf(addr_buf, sizeof(addr_buf), "apple%u@example.com", i);
		(void)snprintf(pass_buf, sizeof(pass_buf), "pw-chk-%u", i);
		add_apple_account(live, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR, addr_buf, pass_buf, ids[i]);
	}

	/* Reads each Apple password once to establish its serial. */
	for (i = 0U; i < 6U; i++) {
		run_op_token(&store, &store.connections[0], 1U + i, ids[i], KL_ONLINE_USE_MAIL, 0U);
		CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 1U + i);
		serials[i] = (uint64_t)number_of(f.body, f.length, ACP_TAG_SERIAL);
		CHECK(serials[i] != 0U);
	}

	/* Rejecting all 6 serials starts 4 Apple password check jobs and queues 2 more. */
	for (i = 0U; i < 6U; i++)
		run_op_token(&store, &store.connections[0], 11U + i, ids[i], KL_ONLINE_USE_MAIL, serials[i]);
	for (i = 0U; i < 4U; i++) {
		wfd[i] = recv_job_fd(channel[1]);
		CHECK(wfd[i] >= 0);
		CHECK(read_frame(wfd[i], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_PASSWORD);
	}
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Reduces uses on queued Apple accounts 4 and 5, bumping their versions while keeping serials. */
	for (i = 4U; i < 6U; i++) {
		run_op_set_uses(&store, &store.connections[0], 100U + i, ids[i], KL_ONLINE_USE_MAIL);
		CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 100U + i);
		CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	}

	/* Completing check 0 retries both stale Apple checks and launches account 4's check in FIFO order. */
	send_job_password_ok(wfd[0], "pw-chk-0", "apple0@example.com");
	(void)close(wfd[0]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 11U);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_SERVER);
	CHECK(number_of(f.body, f.length, ACP_TAG_RETRY_AFTER) == 300);

	wfd[4] = recv_job_fd(channel[1]);
	CHECK(wfd[4] >= 0);
	CHECK(read_frame(wfd[4], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_PASSWORD);
	CHECK(text_of(job_req.body, job_req.length, ACP_TAG_ADDRESS, seen_addr, sizeof(seen_addr)));
	CHECK(strcmp(seen_addr, "apple4@example.com") == 0);
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Completing check 1 launches account 5's check next. */
	send_job_password_ok(wfd[1], "pw-chk-1", "apple1@example.com");
	(void)close(wfd[1]);
	pump_store_jobs(&store);
	CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 12U);
	CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_SERVER);

	wfd[5] = recv_job_fd(channel[1]);
	CHECK(wfd[5] >= 0);
	CHECK(read_frame(wfd[5], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_PASSWORD);
	CHECK(text_of(job_req.body, job_req.length, ACP_TAG_ADDRESS, seen_addr, sizeof(seen_addr)));
	CHECK(strcmp(seen_addr, "apple5@example.com") == 0);
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Completes remaining Apple check workers 2, 3, 4, 5. */
	for (i = 2U; i < 6U; i++) {
		(void)snprintf(addr_buf, sizeof(addr_buf), "apple%u@example.com", i);
		(void)snprintf(pass_buf, sizeof(pass_buf), "pw-chk-%u", i);
		send_job_password_ok(wfd[i], pass_buf, addr_buf);
		(void)close(wfd[i]);
		pump_store_jobs(&store);
		CHECK(read_frame(client_pair[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 11U + i);
		CHECK(number_of(f.body, f.length, ACP_TAG_RESULT) == KL_ONLINE_SERVER);
		CHECK(number_of(f.body, f.length, ACP_TAG_RETRY_AFTER) == 300);
	}
	teardown_queue_store(&store, channel, client_pair, uid);
}

/* Verifies channel_busy stop/resume and global (8) + per-user (4) limits across users. */
static void
test_relaunch_limits_and_channel_busy(
	void)
{
	static struct ac_store store;
	static unsigned char key[32];
	struct ac_live *live0;
	struct ac_live *live1;
	struct passwd *pw;
	struct frame f;
	struct frame job_req;
	struct pollfd empty_poll[1];
	char ids0[5][33];
	char ids1[5][33];
	char secret_buf[64];
	char refresh_buf[64];
	unsigned char filler[2048];
	int channel[2];
	int pair0[2];
	int pair1[2];
	int wfd0[5];
	int wfd1[5];
	int buf_size;
	uid_t uids[2];
	unsigned found_uids;
	unsigned filled;
	unsigned i;
	ssize_t sent;
	ssize_t got;

	/* Part 1: channel_busy stops launch_queued on EAGAIN and resumes after draining. */
	uids[0] = getuid();
	setup_queue_store(&store, key, channel, pair0, uids[0], &live0);
	buf_size = 4096;
	(void)setsockopt(channel[0], SOL_SOCKET, SO_SNDBUF, &buf_size, (socklen_t)sizeof(buf_size));
	(void)setsockopt(channel[1], SOL_SOCKET, SO_RCVBUF, &buf_size, (socklen_t)sizeof(buf_size));
	memset(filler, 0x55, sizeof(filler));
	filled = 0U;
	for (;;) {
		sent = send(channel[0], filler, sizeof(filler), MSG_DONTWAIT);
		if (sent < 0) {
			CHECK(errno == EAGAIN || errno == EWOULDBLOCK);
			break;
		}
		filled++;
		if (filled > 10000U)
			break;
	}
	CHECK(filled > 0U);

	add_oauth_account(live0, KL_ONLINE_USE_MAIL, "rt-busy-0", ids0[0]);
	add_oauth_account(live0, KL_ONLINE_USE_MAIL, "rt-busy-1", ids0[1]);
	run_op_token(&store, &store.connections[0], 1U, ids0[0], KL_ONLINE_USE_MAIL, 0U);
	run_op_token(&store, &store.connections[0], 2U, ids0[1], KL_ONLINE_USE_MAIL, 0U);
	CHECK(ac_refresh_poll_timeout(&store, -1) == 100);
	CHECK(ac_refresh_poll_timeout(&store, 50) == 50);

	/* Drains the filler datagrams and retries queued launches via ac_refresh_poll_handle. */
	for (i = 0U; i < filled; i++) {
		got = recv(channel[1], filler, sizeof(filler), MSG_DONTWAIT);
		CHECK(got == (ssize_t)sizeof(filler));
	}
	memset(empty_poll, 0, sizeof(empty_poll));
	ac_refresh_poll_handle(&store, empty_poll, 0U);
	CHECK(ac_refresh_poll_timeout(&store, -1) == -1);
	for (i = 0U; i < 2U; i++) {
		wfd0[i] = recv_job_fd(channel[1]);
		CHECK(wfd0[i] >= 0);
		CHECK(read_frame(wfd0[i], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
		CHECK(text_of(job_req.body, job_req.length, ACP_TAG_REFRESH, refresh_buf, sizeof(refresh_buf)));
		(void)snprintf(secret_buf, sizeof(secret_buf), "rt-busy-%u", i);
		CHECK(strcmp(refresh_buf, secret_buf) == 0);
		(void)close(wfd0[i]);
	}
	teardown_queue_store(&store, channel, pair0, uids[0]);

	/* Part 2: global (8) and per-user (4) limits across two distinct users with stale queued jobs. */
	found_uids = 0U;
	setpwent();
	while (found_uids < 2U && (pw = getpwent()) != NULL) {
		if (found_uids == 1U && pw->pw_uid == uids[0])
			continue;
		uids[found_uids] = pw->pw_uid;
		found_uids++;
	}
	endpwent();
	CHECK(found_uids == 2U);

	setup_queue_store(&store, key, channel, pair0, uids[0], &live0);
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, pair1) == 0);
	store.connections[1].descriptor = pair1[0];
	store.connections[1].uid = uids[1];
	CHECK(ac_live_get(&store, uids[1], &live1) == 0);

	for (i = 0U; i < 5U; i++) {
		(void)snprintf(secret_buf, sizeof(secret_buf), "rt-u0-%u", i);
		add_oauth_account(live0, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR, secret_buf, ids0[i]);
		(void)snprintf(secret_buf, sizeof(secret_buf), "rt-u1-%u", i);
		add_oauth_account(live1, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR, secret_buf, ids1[i]);
	}

	/* Starts 4 jobs for user 0 (1 queued) and 4 jobs for user 1 (1 queued): 8 total running. */
	for (i = 0U; i < 5U; i++)
		run_op_token(&store, &store.connections[0], 1U + i, ids0[i], KL_ONLINE_USE_MAIL, 0U);
	for (i = 0U; i < 4U; i++) {
		wfd0[i] = recv_job_fd(channel[1]);
		CHECK(wfd0[i] >= 0);
		CHECK(read_frame(wfd0[i], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	}
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	for (i = 0U; i < 5U; i++)
		run_op_token(&store, &store.connections[1], 21U + i, ids1[i], KL_ONLINE_USE_MAIL, 0U);
	for (i = 0U; i < 4U; i++) {
		wfd1[i] = recv_job_fd(channel[1]);
		CHECK(wfd1[i] >= 0);
		CHECK(read_frame(wfd1[i], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	}
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Marks both queued jobs stale via SET_USES. */
	run_op_set_uses(&store, &store.connections[0], 104U, ids0[4], KL_ONLINE_USE_MAIL);
	CHECK(read_frame(pair0[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 104U);
	run_op_set_uses(&store, &store.connections[1], 204U, ids1[4], KL_ONLINE_USE_MAIL);
	CHECK(read_frame(pair1[1], &f) == 0 && f.header.op == ACP_OP_END && f.header.request == 204U);

	/* Completing user 0's first worker launches only user 0's queued job; user 1's waits. */
	send_job_ok(wfd0[0], "at-u0-0", NULL);
	(void)close(wfd0[0]);
	pump_store_jobs(&store);
	CHECK(read_frame(pair0[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 1U);
	wfd0[4] = recv_job_fd(channel[1]);
	CHECK(wfd0[4] >= 0);
	CHECK(read_frame(wfd0[4], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	CHECK(text_of(job_req.body, job_req.length, ACP_TAG_REFRESH, refresh_buf, sizeof(refresh_buf)));
	CHECK(strcmp(refresh_buf, "rt-u0-4") == 0);
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	/* Completing user 1's first worker now launches user 1's queued job. */
	send_job_ok(wfd1[0], "at-u1-0", NULL);
	(void)close(wfd1[0]);
	pump_store_jobs(&store);
	CHECK(read_frame(pair1[1], &f) == 0 && f.header.op == ACP_OP_SECRET && f.header.request == 21U);
	wfd1[4] = recv_job_fd(channel[1]);
	CHECK(wfd1[4] >= 0);
	CHECK(read_frame(wfd1[4], &job_req) == 0 && job_req.header.op == ACP_OP_JOB_REFRESH);
	CHECK(text_of(job_req.body, job_req.length, ACP_TAG_REFRESH, refresh_buf, sizeof(refresh_buf)));
	CHECK(strcmp(refresh_buf, "rt-u1-4") == 0);
	CHECK(recv_job_fd_timeout(channel[1], 20) == -1);

	for (i = 1U; i < 5U; i++) {
		(void)close(wfd0[i]);
		(void)close(wfd1[i]);
	}
	ac_live_drop(&store, uids[1]);
	(void)close(pair1[1]);
	teardown_queue_store(&store, channel, pair0, uids[0]);
}

#endif /* AC_ORDER_WRAP */

int
main(
	int argc,
	char **argv)
{
	(void)signal(SIGPIPE, SIG_IGN);
	if (argc < 2)
		return 2;
#ifndef AC_ORDER_WRAP
	if (strcmp(argv[1], "unit") == 0 && argc == 3) {
		test_client_read(argv[2]);
		test_form_and_grant();
		test_classify();
		test_clocks();
	} else if (strcmp(argv[1], "https") == 0 && argc == 8) {
		run_https_tests(argv[2],
				(unsigned)strtoul(argv[3], NULL, 10),
				(unsigned)strtoul(argv[4], NULL, 10),
				(unsigned)strtoul(argv[5], NULL, 10),
				(unsigned)strtoul(argv[6], NULL, 10),
				(unsigned)strtoul(argv[7], NULL, 10));
	} else if (strcmp(argv[1], "daemon") == 0 && argc == 6) {
		(void)atexit(cleanup_tracked_daemon);
		(void)signal(SIGTERM, on_term_signal);
		(void)signal(SIGINT, on_term_signal);
		run_daemon_tests(argv[2], argv[3], argv[4], argv[5]);
	} else {
		return 2;
	}
#else
	if (strcmp(argv[1], "order") != 0)
		return 2;
	if (argc == 2) {
		run_order_tests();
		test_relaunch_two_stale_oauth();
		test_relaunch_many_stale_oauth();
		test_relaunch_remove();
		test_relaunch_reload_removed();
		test_relaunch_apple_resignin();
		test_relaunch_apple_check();
		test_relaunch_limits_and_channel_busy();
	} else if (argc == 3) {
		if (strcmp(argv[2], "two") == 0)
			test_relaunch_two_stale_oauth();
		else if (strcmp(argv[2], "many") == 0)
			test_relaunch_many_stale_oauth();
		else if (strcmp(argv[2], "remove") == 0)
			test_relaunch_remove();
		else if (strcmp(argv[2], "reload") == 0)
			test_relaunch_reload_removed();
		else if (strcmp(argv[2], "resignin") == 0)
			test_relaunch_apple_resignin();
		else if (strcmp(argv[2], "apple") == 0)
			test_relaunch_apple_check();
		else if (strcmp(argv[2], "limits") == 0)
			test_relaunch_limits_and_channel_busy();
		else
			return 2;
	} else {
		return 2;
	}
#endif
	printf("%s: %u failures\n", argv[1], failures);
	return failures == 0U ? 0 : 1;
}

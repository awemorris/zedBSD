/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for accountd's sign-in page URLs, PKCE values, base64url,
 * the administrator's page and the classification of refusals
 * (userland/desktop/accountd/authorize.h).
 *
 * The expected values are written out from RFC 7636 (appendix B), RFC 4648
 * section 5 and the services' published parameter names; no network is used.
 */

#include "userland/desktop/accountd/authorize.h"
#include "userland/desktop/accountd/protocol.h"
#include "userland/desktop/accountd/provider.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <keiland/keiland_online_account.h>

/* The verifier of RFC 7636 appendix B and the challenge it names. */
#define RFC_VERIFIER	"dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk"
#define RFC_CHALLENGE	"E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"

/* Failure count reported in exit status. */
static unsigned failures;

#define CHECK(condition)	check((condition) != 0, __LINE__, #condition)

static void check(int condition, int line, const char *text);
static void test_proof(void);
static void test_base64url(void);
static void test_redirect_uri(void);
static void test_authorize_url(void);
static void test_admin_url(void);
static void test_classify(void);
static void fill_proof(struct ac_proof *proof);
static void expect_classify(const char *word, const char *description, unsigned result, const char *detail, unsigned retry_after);
static int only_url_safe(const char *text);

/*
 * Runs every check and reports the number of failures.
 */
int
main(void)
{
	/* Checks each part of the sign-in page builder. */
	test_proof();
	test_base64url();
	test_redirect_uri();
	test_authorize_url();
	test_admin_url();
	test_classify();

	/* Reports failed checks in the exit status. */
	if (failures != 0U) {
		printf("authorize: %u failures\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("authorize: 0 failures\n");
	return 0;
}

/* Records a failed condition. */
static void
check(
	int condition,
	int line,
	const char *text)
{
	/* Counts and prints a failed check. */
	if (condition == 0) {
		printf("line %d: %s\n", line, text);
		failures++;
	}
}

/* Checks the PKCE challenge and the random values of one sign-in. */
static void
test_proof(void)
{
	struct ac_proof first;
	struct ac_proof second;
	char challenge[AC_PROOF_TEXT];
	size_t length;
	int error;
	int safe;

	/* Checks the challenge of RFC 7636 appendix B. */
	error = ac_proof_challenge(RFC_VERIFIER, challenge);
	CHECK(error == 0);
	CHECK(strcmp(challenge, RFC_CHALLENGE) == 0);

	/* Makes two sets of values. */
	error = ac_proof_make(&first);
	CHECK(error == 0);
	error = ac_proof_make(&second);
	CHECK(error == 0);

	/* Checks every value is 43 characters of the URL-safe alphabet. */
	length = strlen(first.verifier);
	CHECK(length == 43U);
	length = strlen(first.challenge);
	CHECK(length == 43U);
	length = strlen(first.state);
	CHECK(length == 43U);
	length = strlen(first.nonce);
	CHECK(length == 43U);
	safe = only_url_safe(first.verifier);
	CHECK(safe);
	safe = only_url_safe(first.challenge);
	CHECK(safe);
	safe = only_url_safe(first.state);
	CHECK(safe);
	safe = only_url_safe(first.nonce);
	CHECK(safe);

	/* Checks the values are fresh and differ from each other. */
	CHECK(strcmp(first.verifier, second.verifier) != 0);
	CHECK(strcmp(first.challenge, second.challenge) != 0);
	CHECK(strcmp(first.state, second.state) != 0);
	CHECK(strcmp(first.nonce, second.nonce) != 0);
	CHECK(strcmp(first.verifier, first.state) != 0);
	CHECK(strcmp(first.verifier, first.nonce) != 0);
	CHECK(strcmp(first.state, first.nonce) != 0);

	/* Checks the challenge belongs to the verifier. */
	error = ac_proof_challenge(first.verifier, challenge);
	CHECK(error == 0);
	CHECK(strcmp(challenge, first.challenge) == 0);
}

/* Checks base64url both ways and its refusals. */
static void
test_base64url(void)
{
	static const struct {
		const char *bytes;
		size_t length;
		const char *text;
	} pairs[] = {
		{ "", 0U, "" },
		{ "f", 1U, "Zg" },
		{ "fo", 2U, "Zm8" },
		{ "foo", 3U, "Zm9v" },
		{ "\xfb\xff", 2U, "-_8" }
	};
	unsigned char bytes[16];
	char text[16];
	size_t index;
	size_t got;
	size_t length;
	int error;

	/* Writes and reads back each known pair. */
	for (index = 0U; index < sizeof(pairs) / sizeof(pairs[0]); index++) {
		error = ac_base64url_write((const unsigned char *)pairs[index].bytes, pairs[index].length, text, sizeof(text));
		CHECK(error == 0);
		CHECK(strcmp(text, pairs[index].text) == 0);
		length = strlen(pairs[index].text);
		got = 99U;
		error = ac_base64url_read(pairs[index].text, length, bytes, sizeof(bytes), &got);
		CHECK(error == 0);
		CHECK(got == pairs[index].length);
		CHECK(memcmp(bytes, pairs[index].bytes, pairs[index].length) == 0);
	}

	/* Refuses padding, an impossible length and the other alphabet. */
	error = ac_base64url_read("Zg==", 4U, bytes, sizeof(bytes), &got);
	CHECK(error == EINVAL);
	error = ac_base64url_read("Z", 1U, bytes, sizeof(bytes), &got);
	CHECK(error == EINVAL);
	error = ac_base64url_read("Zm+v", 4U, bytes, sizeof(bytes), &got);
	CHECK(error == EINVAL);

	/* Refuses a destination one byte too small. */
	error = ac_base64url_write((const unsigned char *)"foo", 3U, text, 4U);
	CHECK(error == ENOSPC);
	error = ac_base64url_read("Zm9v", 4U, bytes, 2U, &got);
	CHECK(error == ENOSPC);
}

/* Checks the loopback address a service sends the browser back to. */
static void
test_redirect_uri(void)
{
	const struct ac_provider *work;
	const struct ac_provider *google;
	char uri[128];
	int error;

	/* Builds the address for a Microsoft and a Google row. */
	work = ac_provider_find(KL_ONLINE_SERVICE_MICROSOFT_WORK);
	google = ac_provider_find(KL_ONLINE_SERVICE_GOOGLE);
	error = ac_redirect_uri(work, 49152U, uri, sizeof(uri));
	CHECK(error == 0);
	CHECK(strcmp(uri, "http://localhost:49152/microsoft") == 0);
	error = ac_redirect_uri(google, 49152U, uri, sizeof(uri));
	CHECK(error == 0);
	CHECK(strcmp(uri, "http://127.0.0.1:49152") == 0);

	/* Refuses a destination too small. */
	error = ac_redirect_uri(work, 49152U, uri, 8U);
	CHECK(error == EMSGSIZE);
}

/* Checks the authorization page URL for each case of the sign-in. */
static void
test_authorize_url(void)
{
	const struct ac_provider *work;
	const struct ac_provider *google;
	struct ac_provider moved;
	struct ac_authorization asked;
	struct ac_proof proof;
	static char url[ACP_URL_MAX + 1U];
	static char claims[4097];
	const char *found;
	size_t length;
	int error;

	/* Uses fixed values so the whole text is known. */
	fill_proof(&proof);
	work = ac_provider_find(KL_ONLINE_SERVICE_MICROSOFT_WORK);
	google = ac_provider_find(KL_ONLINE_SERVICE_GOOGLE);

	/* A new Microsoft work account for mail alone. */
	memset(&asked, 0, sizeof(asked));
	asked.provider = work;
	asked.client_id = "app-1";
	asked.redirect_uri = "http://localhost:49152/microsoft";
	asked.proof = &proof;
	asked.uses = KL_ONLINE_USE_MAIL;
	error = ac_authorize_url(&asked, url, sizeof(url));
	CHECK(error == 0);
	CHECK(strcmp(url, "https://login.microsoftonline.com/organizations/oauth2/v2.0/authorize?client_id=app-1&response_type=code&redirect_uri=http%3A%2F%2Flocalhost%3A49152%2Fmicrosoft&response_mode=query&scope=openid%20profile%20offline_access%20User.Read%20Mail.ReadWrite%20Mail.Send&state=st-1&nonce=no-1&code_challenge=" RFC_CHALLENGE "&code_challenge_method=S256&prompt=select_account") == 0);

	/* A Google account signed in again. */
	memset(&asked, 0, sizeof(asked));
	asked.provider = google;
	asked.client_id = "app-2";
	asked.redirect_uri = "http://127.0.0.1:49152";
	asked.proof = &proof;
	asked.uses = KL_ONLINE_USE_CALENDAR;
	asked.address = "a+b@example.com";
	error = ac_authorize_url(&asked, url, sizeof(url));
	CHECK(error == 0);
	CHECK(strcmp(url, "https://accounts.google.com/o/oauth2/v2/auth?client_id=app-2&response_type=code&redirect_uri=http%3A%2F%2F127.0.0.1%3A49152&scope=openid%20email%20profile%20https%3A%2F%2Fwww.googleapis.com%2Fauth%2Fcalendar.events%20https%3A%2F%2Fwww.googleapis.com%2Fauth%2Fcalendar.calendarlist.readonly&state=st-1&nonce=no-1&code_challenge=" RFC_CHALLENGE "&code_challenge_method=S256&login_hint=a%2Bb%40example.com") == 0);

	/* A Microsoft account signed in again carries its address and no prompt. */
	asked.provider = work;
	asked.redirect_uri = "http://localhost:49152/microsoft";
	asked.address = "adele@contoso.example";
	error = ac_authorize_url(&asked, url, sizeof(url));
	CHECK(error == 0);
	found = strstr(url, "&login_hint=adele%40contoso.example");
	CHECK(found != NULL);
	found = strstr(url, "prompt=");
	CHECK(found == NULL);

	/* An address without '@' is treated as a new account. */
	asked.address = "Outlook.com";
	error = ac_authorize_url(&asked, url, sizeof(url));
	CHECK(error == 0);
	found = strstr(url, "&prompt=select_account");
	CHECK(found != NULL);
	found = strstr(url, "login_hint");
	CHECK(found == NULL);

	/* Claims the service asked for come last. */
	asked.address = NULL;
	asked.claims = "{\"a\":1}";
	error = ac_authorize_url(&asked, url, sizeof(url));
	CHECK(error == 0);
	length = strlen(url);
	found = strstr(url, "&claims=%7B%22a%22%3A1%7D");
	CHECK(found != NULL);
	CHECK(found != NULL && found + strlen("&claims=%7B%22a%22%3A1%7D") == url + length);

	/* Large claims fit a whole URL buffer and are dropped from a small one. */
	memset(claims, '"', 4096U);
	claims[4096] = '\0';
	asked.claims = claims;
	error = ac_authorize_url(&asked, url, sizeof(url));
	CHECK(error == 0);
	length = strlen(url);
	CHECK(length > 12288U);
	error = ac_authorize_url(&asked, url, 8192U);
	CHECK(error == 0);
	found = strstr(url, "claims=");
	CHECK(found == NULL);

	/* Too small for even the plain page leaves nothing behind. */
	error = ac_authorize_url(&asked, url, 64U);
	CHECK(error == EMSGSIZE);
	CHECK(url[0] == '\0');

	/* A port other than 443 appears after the host. */
	moved = *work;
	moved.authorize.port = 8443U;
	asked.provider = &moved;
	asked.claims = NULL;
	error = ac_authorize_url(&asked, url, sizeof(url));
	CHECK(error == 0);
	found = strstr(url, "https://login.microsoftonline.com:8443/organizations/oauth2/v2.0/authorize?");
	CHECK(found == url);
}

/* Checks the page an administrator approves the program on. */
static void
test_admin_url(void)
{
	const struct ac_provider *work;
	const struct ac_provider *personal;
	const struct ac_provider *google;
	static char url[ACP_URL_MAX + 1U];
	const char *found;
	int error;

	/* Builds the page of the work account. */
	work = ac_provider_find(KL_ONLINE_SERVICE_MICROSOFT_WORK);
	error = ac_admin_url(work, "app-1", KL_ONLINE_USE_CALENDAR, NULL, "st-1", url, sizeof(url));
	CHECK(error == 0);
	CHECK(strcmp(url, "https://login.microsoftonline.com/organizations/v2.0/adminconsent?client_id=app-1&scope=openid%20profile%20offline_access%20https%3A%2F%2Fgraph.microsoft.com%2FUser.Read%20https%3A%2F%2Fgraph.microsoft.com%2FCalendars.ReadWrite&redirect_uri=http%3A%2F%2Flocalhost%2Fmicrosoft%2Fadmin&state=st-1") == 0);

	/* A known tenant takes the place of "organizations". */
	error = ac_admin_url(work, "app-1", KL_ONLINE_USE_CALENDAR, "72f988bf-86f1-41af-91ab-2d7cd011db47.0a1b", "st-1", url, sizeof(url));
	CHECK(error == 0);
	found = strstr(url, "https://login.microsoftonline.com/72f988bf-86f1-41af-91ab-2d7cd011db47/v2.0/adminconsent?");
	CHECK(found == url);

	/* Anything else is not taken as a tenant. */
	error = ac_admin_url(work, "app-1", KL_ONLINE_USE_CALENDAR, "../x.0a1b", "st-1", url, sizeof(url));
	CHECK(error == 0);
	found = strstr(url, "https://login.microsoftonline.com/organizations/v2.0/adminconsent?");
	CHECK(found == url);

	/* Services without an administrator's page say so. */
	personal = ac_provider_find(KL_ONLINE_SERVICE_MICROSOFT_PERSONAL);
	error = ac_admin_url(personal, "app-1", KL_ONLINE_USE_CALENDAR, NULL, "st-1", url, sizeof(url));
	CHECK(error == ENOTSUP);
	CHECK(url[0] == '\0');
	google = ac_provider_find(KL_ONLINE_SERVICE_GOOGLE);
	error = ac_admin_url(google, "app-2", KL_ONLINE_USE_CALENDAR, NULL, "st-1", url, sizeof(url));
	CHECK(error == ENOTSUP);
	CHECK(url[0] == '\0');
}

/* Checks every code and word of the refusal table. */
static void
test_classify(void)
{
	static const struct {
		const char *number;
		unsigned result;
	} numbers[] = {
		{ "53000", KL_ONLINE_POLICY },
		{ "53001", KL_ONLINE_POLICY },
		{ "53002", KL_ONLINE_POLICY },
		{ "53003", KL_ONLINE_POLICY },
		{ "50005", KL_ONLINE_POLICY },
		{ "50097", KL_ONLINE_POLICY },
		{ "50131", KL_ONLINE_POLICY },
		{ "530032", KL_ONLINE_POLICY },
		{ "50105", KL_ONLINE_POLICY },
		{ "65001", KL_ONLINE_ADMIN },
		{ "90094", KL_ONLINE_ADMIN },
		{ "90095", KL_ONLINE_ADMIN },
		{ "65004", KL_ONLINE_DECLINED },
		{ "700016", KL_ONLINE_NOT_SET_UP }
	};
	static const struct {
		const char *word;
		unsigned result;
	} words[] = {
		{ "admin_policy_enforced", KL_ONLINE_POLICY },
		{ "org_internal", KL_ONLINE_POLICY },
		{ "consent_required", KL_ONLINE_ADMIN },
		{ "access_denied", KL_ONLINE_DECLINED },
		{ "invalid_client", KL_ONLINE_NOT_SET_UP },
		{ "unauthorized_client", KL_ONLINE_NOT_SET_UP },
		{ "redirect_uri_mismatch", KL_ONLINE_NOT_SET_UP },
		{ "invalid_scope", KL_ONLINE_FAILED }
	};
	char description[256];
	char detail[32];
	struct ac_failure failure;
	size_t index;

	/* Checks each service code, which wins over the word. */
	for (index = 0U; index < sizeof(numbers) / sizeof(numbers[0]); index++) {
		(void)snprintf(description, sizeof(description), "AADSTS%s: The user or administrator has not consented to use the application.\r\nTrace ID: 0000", numbers[index].number);
		(void)snprintf(detail, sizeof(detail), "AADSTS%s", numbers[index].number);
		expect_classify("access_denied", description, numbers[index].result, detail, 0U);
	}

	/* Checks each word without a code. */
	for (index = 0U; index < sizeof(words) / sizeof(words[0]); index++)
		expect_classify(words[index].word, NULL, words[index].result, words[index].word, 0U);

	/* A server's own trouble is retried after a minute, whatever the code. */
	expect_classify("server_error", NULL, KL_ONLINE_SERVER, "server_error", 60U);
	expect_classify("temporarily_unavailable", NULL, KL_ONLINE_SERVER, "temporarily_unavailable", 60U);
	expect_classify("server_error", "AADSTS65001: x", KL_ONLINE_SERVER, "AADSTS65001", 60U);

	/* An unknown code falls back to the word; an unusable word says nothing. */
	expect_classify("access_denied", "AADSTS99999: x", KL_ONLINE_DECLINED, "AADSTS99999", 0U);
	expect_classify(NULL, NULL, KL_ONLINE_FAILED, "", 0U);
	expect_classify("a b", NULL, KL_ONLINE_FAILED, "", 0U);

	/* No other text of the description is kept. */
	ac_sign_in_classify("access_denied", "AADSTS65004: x\r\nTrace ID: 0000", &failure);
	CHECK(strstr(failure.detail, "Trace") == NULL);
	CHECK(failure.claims[0] == '\0');
	CHECK(failure.forget == 0);
}

/* Fills the four values of one sign-in with fixed text. */
static void
fill_proof(
	struct ac_proof *proof)
{
	/* The challenge is that of the verifier of RFC 7636. */
	memset(proof, 0, sizeof(*proof));
	(void)snprintf(proof->verifier, sizeof(proof->verifier), "%s", RFC_VERIFIER);
	(void)snprintf(proof->challenge, sizeof(proof->challenge), "%s", RFC_CHALLENGE);
	(void)snprintf(proof->state, sizeof(proof->state), "st-1");
	(void)snprintf(proof->nonce, sizeof(proof->nonce), "no-1");
}

/* Classifies one refusal and compares the outcome. */
static void
expect_classify(
	const char *word,
	const char *description,
	unsigned result,
	const char *detail,
	unsigned retry_after)
{
	struct ac_failure failure;
	int differs;

	/* Classifies and reports the case that failed. */
	ac_sign_in_classify(word, description, &failure);
	differs = strcmp(failure.detail, detail);
	if (failure.result != result || differs != 0 || failure.retry_after != retry_after) {
		printf("classify %s / %s: result %u detail \"%s\" retry %u\n",
		       word == NULL ? "(none)" : word,
		       description == NULL ? "(none)" : description,
		       failure.result,
		       failure.detail,
		       failure.retry_after);
		failures++;
	}
}

/* Reports whether text holds only letters, digits, '-' and '_'. */
static int
only_url_safe(
	const char *text)
{
	size_t length;
	size_t safe;

	/* Counts the leading characters of the alphabet. */
	length = strlen(text);
	safe = strspn(text, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_");
	if (safe != length)
		return 0;

	/* Succeeded: only the alphabet. */
	return 1;
}

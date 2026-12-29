/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for accountd's code exchange (oauth.h) and for reading who
 * signed in (identity.h), against accountd-stub-server.py.
 *
 * Each sign-in fetches the page the way a browser would (the stub answers with
 * a redirect whose code is "stub-code-" and the state), exchanges the code and
 * reads the id_token and Microsoft Graph's /me.  The expected values are those
 * of the stand-in's accounts, written out here.
 *
 *   accountd-identity-host-test MODE-FILE STATS-FILE
 */

#include "userland/desktop/accountd/authorize.h"
#include "userland/desktop/accountd/https.h"
#include "userland/desktop/accountd/identity.h"
#include "userland/desktop/accountd/oauth.h"
#include "userland/desktop/accountd/protocol.h"
#include "userland/desktop/accountd/provider.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <keiland/keiland_online_account.h>

/* The loopback port named in the redirect address; nothing listens there. */
#define TEST_REDIRECT_PORT	49152U

/* The values of one sign-in that stay with the test. */
struct signed_in {
	struct ac_proof proof;
	struct ac_grant grant;
	struct ac_identity identity;
	struct ac_failure failure;
	char redirect[128];
	char code[128];
};

/* The stand-in's mode file, rewritten before each case. */
static const char *mode_path;

/* The stand-in's counters. */
static const char *stats_path;

/* Failure count reported in exit status. */
static unsigned failures;

#define CHECK(condition)	check((condition) != 0, __LINE__, #condition)

static void check(int condition, int line, const char *text);
static void write_mode(const char *text);
static int read_int_field(const char *field);
static int stats_hold(const char *text);
static void client_of(unsigned service, struct ac_client *client);
static int authorize_and_exchange(unsigned service, struct signed_in *sign_in);
static int complete_sign_in(unsigned service, struct signed_in *sign_in);
static int authorize_only(unsigned service, struct signed_in *sign_in);
static int exchange_code(unsigned service, const char *code, const char *verifier, const char *redirect, struct ac_grant *grant, struct ac_failure *failure);
static void test_services(void);
static void test_refused_exchange(void);
static void test_modes(void);
static void expect_mode(const char *mode, unsigned result, unsigned retry_after, const char *detail);
static void test_id_token(void);
static void expect_token(unsigned service, const char *token, int expected);
static void expect_claims(unsigned service, const char *body, int expected);
static char *make_token(const char *body, const char *tail);
static void test_me(void);
static void test_names(void);

/*
 * Runs every case and reports the number of failures.
 */
int
main(
	int argc,
	char **argv)
{
	/* Takes the stand-in's two files. */
	if (argc != 3) {
		fprintf(stderr, "usage: %s MODE-FILE STATS-FILE\n", argv[0]);
		return 2;
	}
	mode_path = argv[1];
	stats_path = argv[2];
	write_mode("{\"mode\":\"ok\"}");

	/* Runs the sign-ins, the refusals and the identity rules. */
	test_services();
	test_refused_exchange();
	test_modes();
	test_id_token();
	test_me();
	test_names();

	/* Reports failed checks in the exit status. */
	if (failures != 0U) {
		printf("identity: %u failures\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("identity: 0 failures\n");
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

/* Replaces the stand-in's mode file as a whole. */
static void
write_mode(
	const char *text)
{
	char temporary[1200];
	FILE *file;
	int status;

	/* Writes beside the file and renames over it. */
	(void)snprintf(temporary, sizeof(temporary), "%s.new", mode_path);
	file = fopen(temporary, "w");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	(void)fputs(text, file);
	(void)fclose(file);
	status = rename(temporary, mode_path);
	CHECK(status == 0);
}

/* Reads one integer counter of the stand-in; -1 when absent. */
static int
read_int_field(
	const char *field)
{
	char buffer[4096];
	char key[128];
	const char *found;
	FILE *file;
	size_t got;
	int value;

	/* Reads the whole small file. */
	file = fopen(stats_path, "r");
	if (file == NULL)
		return -1;
	got = fread(buffer, 1U, sizeof(buffer) - 1U, file);
	(void)fclose(file);
	buffer[got] = '\0';

	/* Takes the number after the name. */
	(void)snprintf(key, sizeof(key), "\"%s\": ", field);
	found = strstr(buffer, key);
	if (found == NULL)
		return -1;
	value = atoi(found + strlen(key));

	/* Succeeded: the counter. */
	return value;
}

/* Reports whether the stand-in's counters hold text. */
static int
stats_hold(
	const char *text)
{
	char buffer[4096];
	const char *found;
	FILE *file;
	size_t got;

	/* Reads the whole small file. */
	file = fopen(stats_path, "r");
	if (file == NULL)
		return 0;
	got = fread(buffer, 1U, sizeof(buffer) - 1U, file);
	(void)fclose(file);
	buffer[got] = '\0';

	/* Looks for the text. */
	found = strstr(buffer, text);
	if (found == NULL)
		return 0;

	/* Succeeded: the text is there. */
	return 1;
}

/* Fills the client settings of the stand-in's service. */
static void
client_of(
	unsigned service,
	struct ac_client *client)
{
	/* Google alone has a secret. */
	memset(client, 0, sizeof(*client));
	if (service == KL_ONLINE_SERVICE_GOOGLE) {
		(void)snprintf(client->id, sizeof(client->id), "test-google-client");
		(void)snprintf(client->secret, sizeof(client->secret), "g-test-secret-val");
		return;
	}
	(void)snprintf(client->id, sizeof(client->id), "test-ms-client");
}

/* Opens the sign-in page as a browser would and remembers the code. */
static int
authorize_only(
	unsigned service,
	struct signed_in *sign_in)
{
	const struct ac_provider *provider;
	struct ac_authorization asked;
	struct ac_client client;
	struct ac_response response;
	static char url[ACP_URL_MAX + 1U];
	const char *path;
	int error;

	/* Makes the values and the page's URL. */
	memset(sign_in, 0, sizeof(*sign_in));
	provider = ac_provider_find(service);
	client_of(service, &client);
	error = ac_proof_make(&sign_in->proof);
	CHECK(error == 0);
	error = ac_redirect_uri(provider, TEST_REDIRECT_PORT, sign_in->redirect, sizeof(sign_in->redirect));
	CHECK(error == 0);
	memset(&asked, 0, sizeof(asked));
	asked.provider = provider;
	asked.client_id = client.id;
	asked.redirect_uri = sign_in->redirect;
	asked.proof = &sign_in->proof;
	asked.uses = KL_ONLINE_USE_MAIL;
	error = ac_authorize_url(&asked, url, sizeof(url));
	CHECK(error == 0);
	if (error != 0)
		return error;

	/* Fetches the page; the stand-in answers with a redirect. */
	path = strchr(url + strlen("https://"), '/');
	CHECK(path != NULL);
	if (path == NULL)
		return EINVAL;
	error = ac_https_exchange(&provider->authorize, "GET", path, NULL, NULL, 0U, &response);
	CHECK(error == 0);
	if (error != 0)
		return error;
	CHECK(response.status == 302);
	ac_response_free(&response);

	/* The code is the state's by the stand-in's rule. */
	(void)snprintf(sign_in->code, sizeof(sign_in->code), "stub-code-%s", sign_in->proof.state);

	/* Succeeded: the page was answered. */
	return 0;
}

/* Exchanges a code for the service's tokens. */
static int
exchange_code(
	unsigned service,
	const char *code,
	const char *verifier,
	const char *redirect,
	struct ac_grant *grant,
	struct ac_failure *failure)
{
	const struct ac_provider *provider;
	struct ac_client client;
	int error;

	/* Calls the code exchange with the stand-in's client. */
	provider = ac_provider_find(service);
	client_of(service, &client);
	error = ac_code_exchange(provider, &client, code, verifier, redirect, grant, failure);
	return error;
}

/* Signs in up to the tokens. */
static int
authorize_and_exchange(
	unsigned service,
	struct signed_in *sign_in)
{
	int error;

	/* Opens the page. */
	error = authorize_only(service, sign_in);
	if (error != 0)
		return error;

	/* Exchanges the code the page gave. */
	error = exchange_code(service, sign_in->code, sign_in->proof.verifier, sign_in->redirect, &sign_in->grant, &sign_in->failure);
	if (error != 0)
		return error;

	/* Succeeded: the tokens are there. */
	return 0;
}

/* Signs in all the way to the identity. */
static int
complete_sign_in(
	unsigned service,
	struct signed_in *sign_in)
{
	const struct ac_provider *provider;
	struct ac_client client;
	int error;

	/* Gets the tokens. */
	error = authorize_and_exchange(service, sign_in);
	CHECK(error == 0);
	if (error != 0)
		return error;

	/* Reads who signed in and asks for the address and name. */
	provider = ac_provider_find(service);
	client_of(service, &client);
	error = ac_identity_read(provider, client.id, sign_in->proof.nonce, sign_in->grant.id_token, &sign_in->identity);
	CHECK(error == 0);
	if (error != 0)
		return error;
	ac_identity_complete(provider, sign_in->grant.access, &sign_in->identity);

	/* Succeeded: the identity is complete. */
	return 0;
}

/* Checks a successful sign-in to each of the three services. */
static void
test_services(void)
{
	static struct signed_in sign_in;
	int me_before;
	int differs;
	int held;
	int error;

	/* A work account. */
	write_mode("{\"mode\":\"ok\"}");
	error = complete_sign_in(KL_ONLINE_SERVICE_MICROSOFT_WORK, &sign_in);
	CHECK(error == 0);
	CHECK(strcmp(sign_in.identity.subject, "72f988bf-86f1-41af-91ab-2d7cd011db47.0a1b2c3d-0000-4000-8000-000000000001") == 0);
	CHECK(strcmp(sign_in.identity.address, "adele.vance@contoso.example") == 0);
	CHECK(strcmp(sign_in.identity.name, "Adele Vance") == 0);
	differs = strncmp(sign_in.grant.refresh, "rt-signin-", strlen("rt-signin-"));
	CHECK(differs == 0);
	CHECK(sign_in.grant.expires == 3599U);
	held = stats_hold("\"client_id\": \"test-ms-client\"");
	CHECK(held);
	held = stats_hold("\"redirect_uri\": \"http://localhost:49152/microsoft\"");
	CHECK(held);
	held = stats_hold("\"code_challenge_method\": \"S256\"");
	CHECK(held);
	held = stats_hold("\"has_client_secret\": false");
	CHECK(held);

	/* A personal account. */
	error = complete_sign_in(KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, &sign_in);
	CHECK(error == 0);
	CHECK(strcmp(sign_in.identity.subject, "9188040d-6c67-4c5b-b112-36a304b66dad.00000000-0000-0000-1111-222233334444") == 0);
	CHECK(strcmp(sign_in.identity.address, "taro@outlook.example") == 0);
	CHECK(strcmp(sign_in.identity.name, "Taro") == 0);
	held = stats_hold("\"has_client_secret\": false");
	CHECK(held);

	/* A Google account asks nothing of /me and sends its secret. */
	me_before = read_int_field("me_count");
	error = complete_sign_in(KL_ONLINE_SERVICE_GOOGLE, &sign_in);
	CHECK(error == 0);
	CHECK(strcmp(sign_in.identity.subject, "110169484474386276334") == 0);
	CHECK(strcmp(sign_in.identity.address, "hanako@example.com") == 0);
	CHECK(strcmp(sign_in.identity.name, "Hanako") == 0);
	CHECK(read_int_field("me_count") == me_before);
	held = stats_hold("\"has_client_secret\": true");
	CHECK(held);
}

/* Checks a code used wrongly or twice, and a reply without the tokens. */
static void
test_refused_exchange(void)
{
	static struct signed_in sign_in;
	static struct ac_grant grant;
	struct ac_failure failure;
	int error;

	/* Another verifier. */
	write_mode("{\"mode\":\"ok\"}");
	error = authorize_only(KL_ONLINE_SERVICE_MICROSOFT_WORK, &sign_in);
	CHECK(error == 0);
	error = exchange_code(KL_ONLINE_SERVICE_MICROSOFT_WORK, sign_in.code, "another-verifier-that-does-not-match-000000", sign_in.redirect, &grant, &failure);
	CHECK(error != 0);
	CHECK(failure.result == KL_ONLINE_FAILED);
	CHECK(strcmp(failure.detail, "AADSTS70008") == 0);
	CHECK(failure.forget == 0);
	CHECK(grant.access[0] == '\0');

	/* Another redirect address. */
	error = authorize_only(KL_ONLINE_SERVICE_MICROSOFT_WORK, &sign_in);
	CHECK(error == 0);
	error = exchange_code(KL_ONLINE_SERVICE_MICROSOFT_WORK, sign_in.code, sign_in.proof.verifier, "http://localhost:49153/microsoft", &grant, &failure);
	CHECK(error != 0);
	CHECK(failure.result == KL_ONLINE_FAILED);
	CHECK(strcmp(failure.detail, "AADSTS70008") == 0);
	CHECK(failure.forget == 0);

	/* The same code a second time. */
	error = authorize_and_exchange(KL_ONLINE_SERVICE_MICROSOFT_WORK, &sign_in);
	CHECK(error == 0);
	error = exchange_code(KL_ONLINE_SERVICE_MICROSOFT_WORK, sign_in.code, sign_in.proof.verifier, sign_in.redirect, &grant, &failure);
	CHECK(error != 0);
	CHECK(failure.result == KL_ONLINE_FAILED);
	CHECK(strcmp(failure.detail, "AADSTS70008") == 0);
	CHECK(failure.forget == 0);

	/* A reply without a refresh token, then without an id_token. */
	write_mode("{\"mode\":\"ok\",\"omit\":[\"refresh_token\"]}");
	error = authorize_and_exchange(KL_ONLINE_SERVICE_MICROSOFT_WORK, &sign_in);
	CHECK(error != 0);
	CHECK(sign_in.failure.result == KL_ONLINE_FAILED);
	CHECK(sign_in.grant.access[0] == '\0');
	write_mode("{\"mode\":\"ok\",\"omit\":[\"id_token\"]}");
	error = authorize_and_exchange(KL_ONLINE_SERVICE_MICROSOFT_WORK, &sign_in);
	CHECK(error != 0);
	CHECK(sign_in.failure.result == KL_ONLINE_FAILED);
}

/* Checks how each kind of failed exchange is classified. */
static void
test_modes(void)
{
	static struct ac_grant grant;
	struct ac_failure failure;
	int error;
	int known;

	/* Trouble on the server's side waits. */
	expect_mode("{\"mode\":\"429\",\"retry_after\":42}", KL_ONLINE_SERVER, 42U, "temporarily_unavailable");
	expect_mode("{\"mode\":\"503\"}", KL_ONLINE_SERVER, 60U, "server_error");
	expect_mode("{\"mode\":\"redirect\"}", KL_ONLINE_SERVER, 600U, "");
	expect_mode("{\"mode\":\"bad_json\"}", KL_ONLINE_SERVER, 600U, "");
	expect_mode("{\"mode\":\"non_json_200\"}", KL_ONLINE_SERVER, 600U, "");

	/* A connection dropped before a reply. */
	write_mode("{\"mode\":\"drop\"}");
	error = exchange_code(KL_ONLINE_SERVICE_MICROSOFT_WORK, "c", "v", "http://localhost:49152/microsoft", &grant, &failure);
	CHECK(error != 0);
	known = 0;
	if (failure.result == KL_ONLINE_OFFLINE)
		known = 1;
	if (failure.result == KL_ONLINE_SERVER)
		known = 1;
	CHECK(known);

	/* Refusals with a code or a word. */
	expect_mode("{\"mode\":\"invalid_client\"}", KL_ONLINE_NOT_SET_UP, 0U, "AADSTS700016");
	expect_mode("{\"mode\":\"interaction_required\",\"claims\":\"x\"}", KL_ONLINE_FAILED, 0U, "AADSTS50076");
	expect_mode("{\"mode\":\"consent_required\"}", KL_ONLINE_ADMIN, 0U, "consent_required");
	write_mode("{\"mode\":\"ok\"}");
}

/* Sets a mode, exchanges a code and compares the classification. */
static void
expect_mode(
	const char *mode,
	unsigned result,
	unsigned retry_after,
	const char *detail)
{
	static struct ac_grant grant;
	struct ac_failure failure;
	int differs;
	int error;

	/* Asks for tokens under the mode. */
	write_mode(mode);
	error = exchange_code(KL_ONLINE_SERVICE_MICROSOFT_WORK, "c", "v", "http://localhost:49152/microsoft", &grant, &failure);
	CHECK(error != 0);

	/* Reports the case that failed. */
	differs = strcmp(failure.detail, detail);
	if (failure.result != result || failure.retry_after != retry_after || differs != 0 ||
	    failure.claims[0] != '\0' || failure.forget != 0) {
		printf("mode %s: result %u retry %u detail \"%s\"\n", mode, failure.result, failure.retry_after, failure.detail);
		failures++;
	}
}

/* Checks which id_tokens are accepted. */
static void
test_id_token(void)
{
	static const char good[] = "{\"aud\":\"test-ms-client\",\"iss\":\"https://127.0.0.1:1/t/v2.0\",\"nonce\":\"N\",\"tid\":\"t\",\"oid\":\"o\"}";
	static char big[24000];
	char *token;

	/* The accepted shape. */
	expect_claims(KL_ONLINE_SERVICE_MICROSOFT_WORK, good, 0);

	/* The wrong audience, issuer and nonce. */
	expect_claims(KL_ONLINE_SERVICE_MICROSOFT_WORK, "{\"aud\":\"other\",\"iss\":\"https://127.0.0.1/\",\"nonce\":\"N\",\"tid\":\"t\",\"oid\":\"o\"}", EPROTO);
	expect_claims(KL_ONLINE_SERVICE_MICROSOFT_WORK, "{\"aud\":[\"test-ms-client\"],\"iss\":\"https://127.0.0.1/\",\"nonce\":\"N\",\"tid\":\"t\",\"oid\":\"o\"}", EPROTO);
	expect_claims(KL_ONLINE_SERVICE_MICROSOFT_WORK, "{\"aud\":\"test-ms-client\",\"iss\":\"https://evil.example/\",\"nonce\":\"N\",\"tid\":\"t\",\"oid\":\"o\"}", EPROTO);
	expect_claims(KL_ONLINE_SERVICE_MICROSOFT_WORK, "{\"aud\":\"test-ms-client\",\"iss\":\"https://127.0.0.1.evil.example/\",\"nonce\":\"N\",\"tid\":\"t\",\"oid\":\"o\"}", EPROTO);
	expect_claims(KL_ONLINE_SERVICE_MICROSOFT_WORK, "{\"aud\":\"test-ms-client\",\"iss\":\"https://127.0.0.1/\",\"nonce\":\"M\",\"tid\":\"t\",\"oid\":\"o\"}", EPROTO);
	expect_claims(KL_ONLINE_SERVICE_MICROSOFT_WORK, "{\"aud\":\"test-ms-client\",\"iss\":\"https://127.0.0.1/\",\"tid\":\"t\",\"oid\":\"o\"}", EPROTO);

	/* A Microsoft subject needs both of its numbers. */
	expect_claims(KL_ONLINE_SERVICE_MICROSOFT_WORK, "{\"aud\":\"test-ms-client\",\"iss\":\"https://127.0.0.1/\",\"nonce\":\"N\",\"oid\":\"o\"}", EPROTO);
	expect_claims(KL_ONLINE_SERVICE_MICROSOFT_WORK, "{\"aud\":\"test-ms-client\",\"iss\":\"https://127.0.0.1/\",\"nonce\":\"N\",\"sub\":\"s\"}", EPROTO);

	/* Text that is not one claims object. */
	expect_claims(KL_ONLINE_SERVICE_MICROSOFT_WORK, "not json", EPROTO);
	expect_claims(KL_ONLINE_SERVICE_MICROSOFT_WORK, "{\"aud\":\"test-ms-client\",\"aud\":\"test-ms-client\",\"iss\":\"https://127.0.0.1/\",\"nonce\":\"N\",\"tid\":\"t\",\"oid\":\"o\"}", EPROTO);

	/* The wrong number of parts and unreadable middles. */
	expect_token(KL_ONLINE_SERVICE_MICROSOFT_WORK, "aGVhZGVy.e30", EPROTO);
	expect_token(KL_ONLINE_SERVICE_MICROSOFT_WORK, "aGVhZGVy.e30.c2ln.c2ln", EPROTO);
	expect_token(KL_ONLINE_SERVICE_MICROSOFT_WORK, "aGVhZGVy..c2ln", EPROTO);
	expect_token(KL_ONLINE_SERVICE_MICROSOFT_WORK, "aGVhZGVy.e3+9.c2ln", EPROTO);

	/* A middle part longer than 16 KiB of claims. */
	memset(big, ' ', sizeof(big) - 1U);
	big[sizeof(big) - 1U] = '\0';
	memcpy(big, good, strlen(good));
	big[17000] = '\0';
	token = make_token(big, "c2ln");
	CHECK(token != NULL);
	if (token != NULL)
		expect_token(KL_ONLINE_SERVICE_MICROSOFT_WORK, token, EPROTO);
	free(token);

	/* An issuer without a scheme, for Google. */
	expect_claims(KL_ONLINE_SERVICE_GOOGLE, "{\"aud\":\"test-google-client\",\"iss\":\"127.0.0.1\",\"nonce\":\"N\",\"sub\":\"s\"}", 0);
}

/* Reads an id_token and compares the answer. */
static void
expect_token(
	unsigned service,
	const char *token,
	int expected)
{
	const struct ac_provider *provider;
	struct ac_client client;
	struct ac_identity identity;
	int error;

	/* Reads the token with the nonce "N". */
	provider = ac_provider_find(service);
	client_of(service, &client);
	error = ac_identity_read(provider, client.id, "N", token, &identity);
	if (error != expected) {
		printf("id_token case (%zu bytes): %d, expected %d\n", strlen(token), error, expected);
		failures++;
	}

	/* A refusal keeps nothing. */
	if (error != 0)
		CHECK(identity.subject[0] == '\0');
}

/* Reads an id_token made from claims and compares the answer. */
static void
expect_claims(
	unsigned service,
	const char *body,
	int expected)
{
	char *token;

	/* Makes the three parts around the claims. */
	token = make_token(body, "c2ln");
	CHECK(token != NULL);
	if (token == NULL)
		return;
	expect_token(service, token, expected);
	free(token);
}

/* Returns a malloc'd "aGVhZGVy.<claims>.<tail>", or NULL. */
static char *
make_token(
	const char *body,
	const char *tail)
{
	char *token;
	size_t length;
	size_t room;
	size_t used;
	int error;

	/* Reserves room for the encoded claims and the two other parts. */
	length = strlen(body);
	room = length * 2U + 64U;
	token = malloc(room);
	if (token == NULL)
		return NULL;

	/* Joins the header, the encoded claims and the signature. */
	(void)snprintf(token, room, "aGVhZGVy.");
	used = strlen(token);
	error = ac_base64url_write((const unsigned char *)body, length, token + used, room - used);
	if (error != 0) {
		free(token);
		return NULL;
	}
	used = strlen(token);
	(void)snprintf(token + used, room - used, ".%s", tail);

	/* Succeeded: the token. */
	return token;
}

/* Checks where the address and name come from when /me says otherwise. */
static void
test_me(void)
{
	static struct signed_in sign_in;
	int error;

	/* A failing /me keeps the id_token's words. */
	write_mode("{\"mode\":\"ok\",\"me\":\"fail\"}");
	error = complete_sign_in(KL_ONLINE_SERVICE_MICROSOFT_WORK, &sign_in);
	CHECK(error == 0);
	CHECK(strcmp(sign_in.identity.address, "adele@contoso.example") == 0);
	CHECK(strcmp(sign_in.identity.name, "Adele Vance") == 0);
	write_mode("{\"mode\":\"ok\",\"me\":\"html\"}");
	error = complete_sign_in(KL_ONLINE_SERVICE_MICROSOFT_WORK, &sign_in);
	CHECK(error == 0);
	CHECK(strcmp(sign_in.identity.address, "adele@contoso.example") == 0);

	/* A null mail falls back to the principal name, an empty one to the id_token. */
	write_mode("{\"mode\":\"ok\",\"me\":{\"mail\":null,\"userPrincipalName\":\"u@x.example\"}}");
	error = complete_sign_in(KL_ONLINE_SERVICE_MICROSOFT_WORK, &sign_in);
	CHECK(error == 0);
	CHECK(strcmp(sign_in.identity.address, "u@x.example") == 0);
	write_mode("{\"mode\":\"ok\",\"me\":{\"mail\":\"\"}}");
	error = complete_sign_in(KL_ONLINE_SERVICE_MICROSOFT_WORK, &sign_in);
	CHECK(error == 0);
	CHECK(strcmp(sign_in.identity.address, "adele@contoso.example") == 0);

	/* With nothing to show, the service's own name is shown. */
	write_mode("{\"mode\":\"ok\",\"me\":\"fail\",\"id_claims\":{\"preferred_username\":null,\"name\":null}}");
	error = complete_sign_in(KL_ONLINE_SERVICE_MICROSOFT_WORK, &sign_in);
	CHECK(error == 0);
	CHECK(strcmp(sign_in.identity.address, "Microsoft 365") == 0);
	CHECK(strcmp(sign_in.identity.name, "Microsoft 365") == 0);
}

/* Checks a long name is cut at a character and an unusable one is replaced. */
static void
test_names(void)
{
	static const char letter[] = "\xe3\x81\x82";
	static struct signed_in sign_in;
	char name[256];
	char mode[512];
	size_t index;
	size_t length;
	int error;

	/* Fifty three-byte letters are 150 bytes; 42 of them fit in 128. */
	name[0] = '\0';
	for (index = 0U; index < 50U; index++)
		(void)strcat(name, letter);
	(void)snprintf(mode, sizeof(mode), "{\"mode\":\"ok\",\"me\":\"fail\",\"id_claims\":{\"name\":\"%s\"}}", name);
	write_mode(mode);
	error = complete_sign_in(KL_ONLINE_SERVICE_MICROSOFT_WORK, &sign_in);
	CHECK(error == 0);
	length = strlen(sign_in.identity.name);
	CHECK(length == 126U);
	CHECK(memcmp(sign_in.identity.name, name, 126U) == 0);

	/* The same from /me. */
	(void)snprintf(mode, sizeof(mode), "{\"mode\":\"ok\",\"me\":{\"displayName\":\"%s\"}}", name);
	write_mode(mode);
	error = complete_sign_in(KL_ONLINE_SERVICE_MICROSOFT_WORK, &sign_in);
	CHECK(error == 0);
	length = strlen(sign_in.identity.name);
	CHECK(length == 126U);

	/* A name with a line break is not used. */
	write_mode("{\"mode\":\"ok\",\"me\":\"fail\",\"id_claims\":{\"name\":\"a\\nb\"}}");
	error = complete_sign_in(KL_ONLINE_SERVICE_MICROSOFT_WORK, &sign_in);
	CHECK(error == 0);
	CHECK(strcmp(sign_in.identity.name, "adele@contoso.example") == 0);
	write_mode("{\"mode\":\"ok\"}");
}

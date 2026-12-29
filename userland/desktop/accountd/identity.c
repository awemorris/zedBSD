/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading who signed in (identity.h).
 *
 * The id_token must be issued for this client, by the service's own host, with
 * the nonce of this sign-in.  A Microsoft user is named by its tenant and
 * object numbers, a Google user by its subject number; an address is never
 * used to compare accounts.  Every buffer holding the token or the claims is
 * wiped before release, and nothing of them is logged.
 */

#include "identity.h"
#include "authorize.h"
#include "https.h"
#include "oauth.h"
#include "protocol.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

/* The longest audience and issuer claims read. */
#define AC_CLAIM_TEXT_MAX	512U

/* The longest name a claim may carry before it is cut to what is shown. */
#define AC_LONG_NAME_MAX	1024U

static int claims_of_token(const char *id_token, struct mj_value **root);
static int claims_check(const struct ac_provider *provider, const char *client_id, const char *nonce, struct mj_value *root);
static int issuer_check(const struct ac_provider *provider, struct mj_value *root);
static int subject_read(const struct ac_provider *provider, struct mj_value *root, struct ac_identity *identity);
static void shown_read(struct mj_value *root, struct ac_identity *identity);
static void profile_read(const struct ac_provider *provider, const char *access, struct ac_identity *identity);
static void profile_take(struct ac_identity *identity, const struct ac_response *response);
static void name_copy(char name[129], const char *text);

/*
 * Reads the identity from an id_token.
 *
 * Returns 0 with subject set, and address and name when the claims carry them,
 * EPROTO when the token is not one this sign-in can accept, or ENOMEM.  On
 * failure identity is empty.
 */
int
ac_identity_read(
	const struct ac_provider *provider,
	const char *client_id,
	const char *nonce,
	const char *id_token,
	struct ac_identity *identity)
{
	struct mj_value *root;
	int error;

	/* Clears the answer before reading. */
	memset(identity, 0, sizeof(*identity));

	/* Takes the claims out of the middle part of the token. */
	root = NULL;
	error = claims_of_token(id_token, &root);
	if (error != 0)
		return error;

	/* Checks the token is for this sign-in and names the user. */
	error = claims_check(provider, client_id, nonce, root);
	if (error == 0)
		error = subject_read(provider, root, identity);
	if (error != 0) {
		ac_json_free(root);
		pk_crypto_wipe(identity, sizeof(*identity));
		return EPROTO;
	}

	/* Takes what is shown, when the claims have it. */
	shown_read(root, identity);
	ac_json_free(root);

	/* Succeeded: the user is named. */
	return 0;
}

/*
 * Completes the identity with the profile page's address and name, where the
 * service has one.
 *
 * A profile page that cannot be read is not a failure: what the id_token said
 * stays, and an address still empty becomes the service's name, a name still
 * empty the address.
 */
void
ac_identity_complete(
	const struct ac_provider *provider,
	const char *access,
	struct ac_identity *identity)
{
	/* Asks the service that keeps the user's address. */
	if (provider->profile.host != NULL)
		profile_read(provider, access, identity);

	/* Shows something for both even when the service told nothing. */
	if (identity->address[0] == '\0')
		(void)snprintf(identity->address, sizeof(identity->address), "%s", provider->display);
	if (identity->name[0] == '\0')
		name_copy(identity->name, identity->address);
}

/* Decodes the claims part of an id_token and reads it; 0, EPROTO or ENOMEM. */
static int
claims_of_token(
	const char *id_token,
	struct mj_value **root)
{
	const char *first;
	const char *second;
	const char *more;
	unsigned char *bytes;
	size_t length;
	size_t got;
	int error;

	/* Splits the token into its three parts at the two dots. */
	first = strchr(id_token, '.');
	if (first == NULL)
		return EPROTO;
	second = strchr(first + 1, '.');
	if (second == NULL)
		return EPROTO;
	more = strchr(second + 1, '.');
	if (more != NULL)
		return EPROTO;
	length = (size_t)(second - (first + 1));
	if (length == 0U)
		return EPROTO;

	/* Decodes the middle part, no larger than a token may be. */
	bytes = malloc(ACP_SECRET_MAX);
	if (bytes == NULL)
		return ENOMEM;
	got = 0U;
	error = ac_base64url_read(first + 1, length, bytes, ACP_SECRET_MAX, &got);

	/* Reads it as one JSON object, and wipes the decoded bytes at once. */
	if (error == 0)
		error = ac_json_read((const char *)bytes, got, root);
	pk_crypto_wipe(bytes, ACP_SECRET_MAX);
	free(bytes);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return EPROTO;

	/* Succeeded: the claims are read. */
	return 0;
}

/* Checks the audience, issuer and nonce of the claims; 0 or EPROTO. */
static int
claims_check(
	const struct ac_provider *provider,
	const char *client_id,
	const char *nonce,
	struct mj_value *root)
{
	char text[AC_CLAIM_TEXT_MAX];
	size_t expected;
	size_t length;
	int differs;
	int same;
	int error;

	/* The token must be for this client. */
	error = ac_json_text(root, "aud", text, sizeof(text));
	if (error != 0)
		return EPROTO;
	differs = strcmp(text, client_id);
	if (differs != 0)
		return EPROTO;

	/* It must come from the service's own host. */
	error = issuer_check(provider, root);
	if (error != 0)
		return EPROTO;

	/* It must answer this sign-in's nonce. */
	error = ac_json_text(root, "nonce", text, sizeof(text));
	if (error != 0)
		return EPROTO;
	expected = strlen(nonce);
	length = strlen(text);
	if (length != expected)
		return EPROTO;
	same = pk_crypto_equal((const uint8_t *)text, (const uint8_t *)nonce, length);
	if (same != 1)
		return EPROTO;

	/* Succeeded: the token belongs to this sign-in. */
	return 0;
}

/* Checks the issuer's host is the authorization page's host; 0 or EPROTO. */
static int
issuer_check(
	const struct ac_provider *provider,
	struct mj_value *root)
{
	char issuer[AC_CLAIM_TEXT_MAX];
	char *host;
	size_t length;
	int differs;
	int same;
	int error;

	/* Reads the issuer. */
	error = ac_json_text(root, "iss", issuer, sizeof(issuer));
	if (error != 0)
		return EPROTO;

	/* Skips the scheme and cuts the host at what follows it. */
	host = issuer;
	differs = strncmp(issuer, "https://", 8U);
	if (differs == 0)
		host = issuer + 8;
	length = strcspn(host, "/:");
	host[length] = '\0';

	/* The whole host must be the service's. */
	same = ac_text_equal_ci(host, provider->authorize.host);
	if (same != 1)
		return EPROTO;

	/* Succeeded: the service issued it. */
	return 0;
}

/* Builds the subject that accounts are compared by; 0 or EPROTO. */
static int
subject_read(
	const struct ac_provider *provider,
	struct mj_value *root,
	struct ac_identity *identity)
{
	char tenant[AC_CLAIM_TEXT_MAX];
	char object[AC_CLAIM_TEXT_MAX];
	int tenant_error;
	int object_error;
	int written;
	int error;

	/* Microsoft names a user by the tenant and the object in it. */
	tenant_error = ac_json_text(root, "tid", tenant, sizeof(tenant));
	object_error = ac_json_text(root, "oid", object, sizeof(object));
	if (tenant_error == 0 && object_error == 0) {
		written = snprintf(identity->subject, sizeof(identity->subject), "%s.%s", tenant, object);
		if (written < 0 || (size_t)written >= sizeof(identity->subject))
			return EPROTO;
		return 0;
	}

	/* One number without the other, or an unusable one, names nobody. */
	if (tenant_error != ENOENT || object_error != ENOENT)
		return EPROTO;

	/* A Microsoft token without them cannot be told apart by its "sub". */
	if (provider->profile.host != NULL)
		return EPROTO;
	error = ac_json_text(root, "sub", identity->subject, sizeof(identity->subject));
	if (error != 0)
		return EPROTO;

	/* Succeeded: the user is named. */
	return 0;
}

/* Takes the address and name the claims carry; a missing or odd one stays empty. */
static void
shown_read(
	struct mj_value *root,
	struct ac_identity *identity)
{
	char name[AC_LONG_NAME_MAX];
	int error;

	/* The sign-in name, else the address. */
	error = ac_json_text(root, "preferred_username", identity->address, sizeof(identity->address));
	if (error != 0)
		error = ac_json_text(root, "email", identity->address, sizeof(identity->address));
	if (error != 0)
		identity->address[0] = '\0';

	/* The name, cut to what is shown. */
	error = ac_json_text(root, "name", name, sizeof(name));
	if (error == 0)
		name_copy(identity->name, name);
}

/* Reads the profile page with the access token and takes its address and name. */
static void
profile_read(
	const struct ac_provider *provider,
	const char *access,
	struct ac_identity *identity)
{
	struct ac_response response;
	char *authorization;
	size_t room;
	int transport;
	int status;

	/* Builds the bearer header. */
	room = strlen(access) + sizeof("Bearer ");
	authorization = malloc(room);
	if (authorization == NULL)
		return;
	(void)snprintf(authorization, room, "Bearer %s", access);

	/* Asks for the profile and wipes the header. */
	memset(&response, 0, sizeof(response));
	transport = ac_https_exchange(&provider->profile, "GET", NULL, authorization, NULL, 0U, &response);
	pk_crypto_wipe(authorization, room);
	free(authorization);

	/* Uses only a complete JSON answer; anything else keeps the id_token's words. */
	status = 0;
	if (transport == 0)
		status = response.status;
	if (status == 200)
		profile_take(identity, &response);
	else
		syslog(LOG_WARNING, "profile for service %u failed: HTTP %d", provider->service, status);
	ac_response_free(&response);
}

/* Replaces the address and name with those of a profile answer. */
static void
profile_take(
	struct ac_identity *identity,
	const struct ac_response *response)
{
	struct mj_value *root;
	char address[256];
	char name[AC_LONG_NAME_MAX];
	int is_json;
	int error;

	/* The answer must be one JSON object. */
	is_json = ac_text_equal_ci(response->type, "application/json");
	root = NULL;
	error = EINVAL;
	if (is_json != 0 && response->body != NULL)
		error = ac_json_read(response->body, response->length, &root);
	if (error != 0) {
		syslog(LOG_WARNING, "profile answer could not be read");
		return;
	}

	/* The mail address, else the name the account signs in with. */
	error = ac_json_text(root, "mail", address, sizeof(address));
	if (error != 0)
		error = ac_json_text(root, "userPrincipalName", address, sizeof(address));
	if (error == 0)
		(void)snprintf(identity->address, sizeof(identity->address), "%s", address);

	/* The name shown. */
	error = ac_json_text(root, "displayName", name, sizeof(name));
	if (error == 0)
		name_copy(identity->name, name);
	ac_json_free(root);
}

/* Copies a name of at most 128 bytes, ending at a whole character. */
static void
name_copy(
	char name[129],
	const char *text)
{
	size_t length;

	/* Keeps the whole name when it fits. */
	length = strlen(text);
	if (length > ACP_NAME_MAX) {
		length = ACP_NAME_MAX;
		while (length > 0U && ((unsigned char)text[length] & 0xc0U) == 0x80U)
			length--;
	}
	memcpy(name, text, length);
	name[length] = '\0';
}

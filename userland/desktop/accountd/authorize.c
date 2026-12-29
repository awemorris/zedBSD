/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page of one OAuth sign-in (authorize.h): the PKCE values, the URLs the
 * browser opens and the classification of a refusal.
 *
 * The service's hosts and paths come from the provider table alone.  A URL is
 * written into the caller's buffer; an error description is read only for the
 * service's numbered code, and no other text of it is kept.
 */

#include "authorize.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <keiland/keiland_online_account.h>

/* The alphabet of base64url (RFC 4648 section 5). */
#define AC_BASE64URL		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"

/* The bytes of one random value of a sign-in. */
#define AC_RANDOM_BYTES		32U

/* The longest tenant number: 36 characters of hexadecimal and '-'. */
#define AC_TENANT_LEN		36U

/* The first segment of an administrator's path that a tenant number replaces. */
#define AC_ADMIN_ANY_TENANT	"/organizations"

/* One entry of the tables that turn a service's code or word into a result. */
struct ac_refusal {
	const char *text;
	unsigned result;
};

/*
 * The service's numbered codes that decide what the user is told.  A code
 * not listed falls through to the error word.
 */
static const struct ac_refusal ac_refusal_codes[] = {
	{ "AADSTS53000", KL_ONLINE_POLICY },
	{ "AADSTS53001", KL_ONLINE_POLICY },
	{ "AADSTS53002", KL_ONLINE_POLICY },
	{ "AADSTS53003", KL_ONLINE_POLICY },
	{ "AADSTS50005", KL_ONLINE_POLICY },
	{ "AADSTS50097", KL_ONLINE_POLICY },
	{ "AADSTS50131", KL_ONLINE_POLICY },
	{ "AADSTS530032", KL_ONLINE_POLICY },
	{ "AADSTS50105", KL_ONLINE_POLICY },
	{ "AADSTS65001", KL_ONLINE_ADMIN },
	{ "AADSTS90094", KL_ONLINE_ADMIN },
	{ "AADSTS90095", KL_ONLINE_ADMIN },
	{ "AADSTS65004", KL_ONLINE_DECLINED },
	{ "AADSTS700016", KL_ONLINE_NOT_SET_UP }
};

/*
 * The error words that say the organization's policy refused.  They are looked
 * up before the numbered codes, so they decide whatever code comes with them.
 */
static const struct ac_refusal ac_refusal_policy_words[] = {
	{ "admin_policy_enforced", KL_ONLINE_POLICY },
	{ "org_internal", KL_ONLINE_POLICY }
};

/* The error words that decide when no numbered code does. */
static const struct ac_refusal ac_refusal_words[] = {
	{ "consent_required", KL_ONLINE_ADMIN },
	{ "access_denied", KL_ONLINE_DECLINED },
	{ "invalid_client", KL_ONLINE_NOT_SET_UP },
	{ "unauthorized_client", KL_ONLINE_NOT_SET_UP },
	{ "redirect_uri_mismatch", KL_ONLINE_NOT_SET_UP }
};

static int base64url_value(int character);
static int random_text(char text[AC_PROOF_TEXT]);
static int authorize_url_build(const struct ac_authorization *asked, int with_claims, char *url, size_t size);
static int url_join(const struct ac_endpoint *to, const char *path, const struct ac_form *form, char *url, size_t size);
static int admin_scopes(const struct ac_provider *provider, unsigned uses, char *scopes, size_t size);
static int admin_path_of(const char *admin_path, const char *subject, char *path, size_t size);
static int subject_names_tenant(const char *subject);
static int refusal_find(const struct ac_refusal *table, size_t count, const char *text, unsigned *result);
static int form_error(int error);

/*
 * Writes bytes as base64url without padding.
 *
 * Returns 0, or ENOSPC when text cannot hold the characters and the NUL.
 */
int
ac_base64url_write(
	const unsigned char *bytes,
	size_t length,
	char *text,
	size_t size)
{
	static const char alphabet[] = AC_BASE64URL;
	uint32_t group;
	size_t needed;
	size_t index;
	size_t used;
	size_t left;

	/* Four characters each three bytes, a shorter last group, and the NUL. */
	needed = length / 3U * 4U;
	if (length % 3U != 0U)
		needed += length % 3U + 1U;
	if (needed + 1U > size)
		return ENOSPC;

	/* Writes each group of up to three bytes. */
	used = 0U;
	for (index = 0U; index < length; index += 3U) {
		left = length - index;
		group = (uint32_t)bytes[index] << 16;
		if (left > 1U)
			group |= (uint32_t)bytes[index + 1U] << 8;
		if (left > 2U)
			group |= (uint32_t)bytes[index + 2U];
		text[used++] = alphabet[(group >> 18) & 0x3fU];
		text[used++] = alphabet[(group >> 12) & 0x3fU];
		if (left > 1U)
			text[used++] = alphabet[(group >> 6) & 0x3fU];
		if (left > 2U)
			text[used++] = alphabet[group & 0x3fU];
	}
	text[used] = '\0';

	/* Succeeded: the text is written. */
	return 0;
}

/*
 * Reads base64url without padding.
 *
 * The length is given, so a part of a longer text can be read.  Returns 0 with
 * got bytes, EINVAL for a character outside the alphabet (padding included) or
 * a length no encoding has, or ENOSPC.
 */
int
ac_base64url_read(
	const char *text,
	size_t length,
	unsigned char *bytes,
	size_t size,
	size_t *got)
{
	uint32_t group;
	size_t needed;
	size_t index;
	size_t used;
	size_t take;
	size_t place;
	int value;

	/* A lone trailing character encodes nothing. */
	if (length % 4U == 1U)
		return EINVAL;

	/* Refuses a destination too small for the decoded bytes. */
	needed = length / 4U * 3U + (length % 4U) * 3U / 4U;
	if (needed > size)
		return ENOSPC;

	/* Reads each group of up to four characters. */
	used = 0U;
	for (index = 0U; index < length; index += 4U) {
		take = length - index;
		if (take > 4U)
			take = 4U;
		group = 0U;
		for (place = 0U; place < 4U; place++) {
			value = 0;
			if (place < take)
				value = base64url_value((unsigned char)text[index + place]);
			if (value < 0)
				return EINVAL;
			group = group << 6 | (uint32_t)value;
		}
		bytes[used++] = (unsigned char)(group >> 16);
		if (take > 2U)
			bytes[used++] = (unsigned char)(group >> 8);
		if (take > 3U)
			bytes[used++] = (unsigned char)group;
	}
	*got = used;

	/* Succeeded: the bytes are read. */
	return 0;
}

/*
 * Writes the S256 code challenge of a verifier (RFC 7636 section 4.2).
 *
 * Returns 0 or an errno value from the digest.
 */
int
ac_proof_challenge(
	const char *verifier,
	char challenge[AC_PROOF_TEXT])
{
	struct pk_crypto_part part;
	uint8_t hash[PK_SHA256_SIZE];
	int error;

	/* Hashes the verifier's characters, without the NUL. */
	part.data = (const uint8_t *)verifier;
	part.size = strlen(verifier);
	error = pk_crypto_sha256(&part, 1U, hash);
	if (error != 0)
		return error;

	/* Writes the digest as base64url. */
	error = ac_base64url_write(hash, sizeof(hash), challenge, AC_PROOF_TEXT);
	pk_crypto_wipe(hash, sizeof(hash));
	if (error != 0)
		return error;

	/* Succeeded: the challenge is written. */
	return 0;
}

/*
 * Makes the random values of one sign-in: the code verifier, its challenge,
 * the state and the nonce.
 *
 * Returns 0, or an errno value with proof wiped.
 */
int
ac_proof_make(
	struct ac_proof *proof)
{
	int error;

	/* Clears the values before filling them. */
	memset(proof, 0, sizeof(*proof));

	/* Draws the verifier. */
	error = random_text(proof->verifier);
	if (error != 0)
		goto failed;

	/* Draws the state. */
	error = random_text(proof->state);
	if (error != 0)
		goto failed;

	/* Draws the nonce. */
	error = random_text(proof->nonce);
	if (error != 0)
		goto failed;

	/* Derives the challenge sent with the page. */
	error = ac_proof_challenge(proof->verifier, proof->challenge);
	if (error != 0)
		goto failed;

	/* Succeeded: the sign-in has its values. */
	return 0;

failed:
	/* Leaves no partial secret behind. */
	pk_crypto_wipe(proof, sizeof(*proof));
	return error;
}

/*
 * Writes the loopback address the service sends the browser back to
 * (RFC 8252 section 7.3).
 *
 * Returns 0 or EMSGSIZE.
 */
int
ac_redirect_uri(
	const struct ac_provider *provider,
	unsigned port,
	char *uri,
	size_t size)
{
	int written;

	/* Joins the service's host form, the port and the path. */
	written = snprintf(uri, size, "http://%s:%u%s", provider->redirect_host, port, provider->redirect_path);
	if (written < 0 || (size_t)written >= size)
		return EMSGSIZE;

	/* Succeeded: the address is written. */
	return 0;
}

/*
 * Writes the scopes of the uses: those every sign-in asks for, then mail,
 * calendar and storage for the bits that are set, one space between.
 *
 * Returns 0 or EMSGSIZE.
 */
int
ac_scopes_of_uses(
	const struct ac_provider *provider,
	unsigned uses,
	char *scopes,
	size_t size)
{
	const char *mail;
	const char *calendar;
	const char *storage;
	const char *mail_space;
	const char *calendar_space;
	const char *storage_space;
	int written;

	/* Picks each use's scopes, or nothing for a use not asked for. */
	mail = "";
	mail_space = "";
	if ((uses & KL_ONLINE_USE_MAIL) != 0U) {
		mail = provider->scope_mail;
		mail_space = " ";
	}
	calendar = "";
	calendar_space = "";
	if ((uses & KL_ONLINE_USE_CALENDAR) != 0U) {
		calendar = provider->scope_calendar;
		calendar_space = " ";
	}
	storage = "";
	storage_space = "";
	if ((uses & KL_ONLINE_USE_STORAGE) != 0U) {
		storage = provider->scope_storage;
		storage_space = " ";
	}

	/* Joins them in the order mail, calendar, storage. */
	written = snprintf(scopes, size, "%s%s%s%s%s%s%s", provider->scope_always, mail_space, mail, calendar_space, calendar, storage_space, storage);
	if (written < 0 || (size_t)written >= size)
		return EMSGSIZE;

	/* Succeeded: the scope list is written. */
	return 0;
}

/*
 * Writes the URL of the authorization page.
 *
 * The claims the service asked for are left out when the URL would not fit
 * with them.  Returns 0, EMSGSIZE or ENOMEM; url is empty on failure.
 */
int
ac_authorize_url(
	const struct ac_authorization *asked,
	char *url,
	size_t size)
{
	int with_claims;
	int error;

	/* Includes the claims when the service asked for any. */
	with_claims = 0;
	if (asked->claims != NULL && asked->claims[0] != '\0')
		with_claims = 1;

	/* Builds the URL, and once more without the claims when they do not fit. */
	error = authorize_url_build(asked, with_claims, url, size);
	if (error == EMSGSIZE && with_claims != 0)
		error = authorize_url_build(asked, 0, url, size);
	if (error != 0)
		return error;

	/* Succeeded: the page's URL is written. */
	return 0;
}

/*
 * Writes the URL an administrator of an organization approves the program on.
 *
 * subject is that of the account signed in again, or NULL; its tenant narrows
 * the page to that organization.  Returns 0, ENOTSUP for a service without
 * such a page, EMSGSIZE or ENOMEM; url is empty on failure.
 */
int
ac_admin_url(
	const struct ac_provider *provider,
	const char *client_id,
	unsigned uses,
	const char *subject,
	const char *state,
	char *url,
	size_t size)
{
	struct ac_form form;
	char path[128];
	char redirect[128];
	char scopes[1024];
	int written;
	int error;

	/* Refuses a service that has no page for an administrator. */
	if (size > 0U)
		url[0] = '\0';
	if (provider->admin_path == NULL)
		return ENOTSUP;

	/* Chooses the organization the page is for. */
	error = admin_path_of(provider->admin_path, subject, path, sizeof(path));
	if (error != 0)
		return error;

	/* Writes the address the administrator is sent back to, with no port. */
	written = snprintf(redirect, sizeof(redirect), "http://%s%s/admin", provider->redirect_host, provider->redirect_path);
	if (written < 0 || (size_t)written >= sizeof(redirect))
		return EMSGSIZE;

	/* Writes the scopes fully qualified, as the approval page wants them. */
	error = admin_scopes(provider, uses, scopes, sizeof(scopes));
	if (error != 0)
		return error;

	/* Encodes the page's parameters. */
	memset(&form, 0, sizeof(form));
	error = ac_form_add(&form, "client_id", client_id);
	if (error == 0)
		error = ac_form_add(&form, "scope", scopes);
	if (error == 0)
		error = ac_form_add(&form, "redirect_uri", redirect);
	if (error == 0)
		error = ac_form_add(&form, "state", state);
	if (error != 0) {
		ac_form_free(&form);
		error = form_error(error);
		return error;
	}

	/* Joins the page's address and its parameters. */
	error = url_join(&provider->authorize, path, &form, url, size);
	ac_form_free(&form);
	if (error != 0)
		return error;

	/* Succeeded: the approval page's URL is written. */
	return 0;
}

/*
 * Classifies what the service said when it refused a sign-in.
 *
 * word is the error value and description the error_description, either of
 * which may be NULL.  failure->detail gets the numbered code when there is one
 * and the word otherwise; no other text of the description is copied.
 */
void
ac_sign_in_classify(
	const char *word,
	const char *description,
	struct ac_failure *failure)
{
	const char *kept;
	char code[129];
	size_t length;
	int valid;
	int has_code;
	int found;
	int differs;

	/* Starts from an empty outcome. */
	memset(failure, 0, sizeof(*failure));

	/* Takes the word only when it is safe to keep. */
	kept = "";
	if (word != NULL) {
		length = strlen(word);
		valid = ac_error_word_valid(word, length);
		if (valid != 0)
			kept = word;
	}

	/* Reads the numbered code, if the description carries one. */
	code[0] = '\0';
	has_code = 0;
	if (description != NULL)
		has_code = ac_aadsts_read(description, code);

	/* Keeps the code, or the word, as the detail shown. */
	if (has_code != 0)
		(void)snprintf(failure->detail, sizeof(failure->detail), "%s", code);
	else
		(void)snprintf(failure->detail, sizeof(failure->detail), "%s", kept);

	/* A server's own trouble is worth another try after a minute. */
	differs = strcmp(kept, "server_error");
	if (differs != 0)
		differs = strcmp(kept, "temporarily_unavailable");
	if (differs == 0) {
		failure->result = KL_ONLINE_SERVER;
		failure->retry_after = 60U;
		return;
	}

	/* The organization's policy words come before the codes. */
	found = refusal_find(ac_refusal_policy_words, sizeof(ac_refusal_policy_words) / sizeof(ac_refusal_policy_words[0]), kept, &failure->result);
	if (found != 0)
		return;

	/* The numbered code is more precise than the word. */
	found = refusal_find(ac_refusal_codes, sizeof(ac_refusal_codes) / sizeof(ac_refusal_codes[0]), code, &failure->result);
	if (found != 0)
		return;

	/* The word decides when no code did. */
	found = refusal_find(ac_refusal_words, sizeof(ac_refusal_words) / sizeof(ac_refusal_words[0]), kept, &failure->result);
	if (found != 0)
		return;

	/* Anything else is a plain failure. */
	failure->result = KL_ONLINE_FAILED;
}

/* Returns the value of one base64url character, or -1. */
static int
base64url_value(
	int character)
{
	/* The letters, the digits and the two characters of the URL alphabet. */
	if (character >= 'A' && character <= 'Z')
		return character - 'A';
	if (character >= 'a' && character <= 'z')
		return character - 'a' + 26;
	if (character >= '0' && character <= '9')
		return character - '0' + 52;
	if (character == '-')
		return 62;
	if (character == '_')
		return 63;

	/* Outside the alphabet. */
	return -1;
}

/* Draws 32 random bytes and writes them as base64url. */
static int
random_text(
	char text[AC_PROOF_TEXT])
{
	uint8_t bytes[AC_RANDOM_BYTES];
	int error;

	/* Draws the bytes. */
	error = pk_crypto_random(bytes, sizeof(bytes));
	if (error != 0)
		return error;

	/* Writes them and wipes the bytes. */
	error = ac_base64url_write(bytes, sizeof(bytes), text, AC_PROOF_TEXT);
	pk_crypto_wipe(bytes, sizeof(bytes));
	if (error != 0)
		return error;

	/* Succeeded: one random value. */
	return 0;
}

/* Builds the authorization page's URL, with or without the claims; 0, EMSGSIZE or ENOMEM. */
static int
authorize_url_build(
	const struct ac_authorization *asked,
	int with_claims,
	char *url,
	size_t size)
{
	const struct ac_provider *provider;
	const char *at_sign;
	struct ac_form form;
	char scopes[2048];
	int again;
	int error;

	/* Empties the URL so a failure leaves nothing behind. */
	if (size > 0U)
		url[0] = '\0';
	provider = asked->provider;

	/* Lists what the sign-in asks for. */
	error = ac_scopes_of_uses(provider, asked->uses, scopes, sizeof(scopes));
	if (error != 0)
		return error;

	/* Encodes the parameters every sign-in has, in the order the pages document. */
	memset(&form, 0, sizeof(form));
	error = ac_form_add(&form, "client_id", asked->client_id);
	if (error == 0)
		error = ac_form_add(&form, "response_type", "code");
	if (error == 0)
		error = ac_form_add(&form, "redirect_uri", asked->redirect_uri);
	if (error == 0 && provider->response_mode != NULL)
		error = ac_form_add(&form, "response_mode", provider->response_mode);
	if (error == 0)
		error = ac_form_add(&form, "scope", scopes);
	if (error == 0)
		error = ac_form_add(&form, "state", asked->proof->state);
	if (error == 0)
		error = ac_form_add(&form, "nonce", asked->proof->nonce);
	if (error == 0)
		error = ac_form_add(&form, "code_challenge", asked->proof->challenge);
	if (error == 0)
		error = ac_form_add(&form, "code_challenge_method", "S256");

	/* Names the account being signed in again, or asks which account is meant. */
	again = 0;
	if (asked->address != NULL) {
		at_sign = strchr(asked->address, '@');
		if (at_sign != NULL)
			again = 1;
	}
	if (error == 0 && again != 0)
		error = ac_form_add(&form, "login_hint", asked->address);
	if (error == 0 && again == 0 && provider->select_account != 0)
		error = ac_form_add(&form, "prompt", "select_account");

	/* Sends back what the service asked for on the last renewal. */
	if (error == 0 && with_claims != 0)
		error = ac_form_add(&form, "claims", asked->claims);
	if (error != 0) {
		ac_form_free(&form);
		error = form_error(error);
		return error;
	}

	/* Joins the page's address and its parameters. */
	error = url_join(&provider->authorize, provider->authorize.path, &form, url, size);
	ac_form_free(&form);
	if (error != 0)
		return error;

	/* Succeeded: the URL is written. */
	return 0;
}

/* Writes https://host[:port]path?form into url; 0 or EMSGSIZE. */
static int
url_join(
	const struct ac_endpoint *to,
	const char *path,
	const struct ac_form *form,
	char *url,
	size_t size)
{
	char port[16];
	int written;

	/* Names the port only when it is not the one HTTPS has. */
	port[0] = '\0';
	if (to->port != 443U)
		(void)snprintf(port, sizeof(port), ":%u", to->port);

	/* Writes the whole URL, leaving it empty when it does not fit. */
	written = snprintf(url, size, "https://%s%s%s?%s", to->host, port, path, form->bytes);
	if (written < 0 || (size_t)written >= size) {
		if (size > 0U)
			url[0] = '\0';
		return EMSGSIZE;
	}

	/* Succeeded: the URL fits. */
	return 0;
}

/* Writes the scopes of the approval page, those of Microsoft Graph fully qualified; 0 or EMSGSIZE. */
static int
admin_scopes(
	const struct ac_provider *provider,
	unsigned uses,
	char *scopes,
	size_t size)
{
	static const char *const plain[] = { "openid", "profile", "email", "offline_access" };
	char asked[512];
	const char *cursor;
	const char *end;
	const char *prefix;
	size_t length;
	size_t used;
	size_t index;
	size_t word_length;
	int differs;
	int written;
	int error;

	/* Lists the scopes as the sign-in names them. */
	error = ac_scopes_of_uses(provider, uses, asked, sizeof(asked));
	if (error != 0)
		return error;

	/* Rewrites each word, qualifying those that are not the sign-in's own. */
	used = 0U;
	cursor = asked;
	while (*cursor != '\0') {
		while (*cursor == ' ')
			cursor++;
		if (*cursor == '\0')
			break;
		end = cursor;
		while (*end != '\0' && *end != ' ')
			end++;
		length = (size_t)(end - cursor);

		/* Keeps the OpenID words as they are. */
		prefix = AC_MS_GRAPH_PREFIX;
		for (index = 0U; index < sizeof(plain) / sizeof(plain[0]); index++) {
			word_length = strlen(plain[index]);
			differs = 1;
			if (word_length == length)
				differs = memcmp(cursor, plain[index], length);
			if (differs == 0)
				prefix = "";
		}

		/* Appends the word after a space from the earlier ones. */
		written = snprintf(scopes + used, size - used, "%s%s%.*s", used == 0U ? "" : " ", prefix, (int)length, cursor);
		if (written < 0 || (size_t)written >= size - used)
			return EMSGSIZE;
		used += (size_t)written;
		cursor = end;
	}

	/* Succeeded: the qualified list is written. */
	return 0;
}

/* Writes the approval path, narrowed to the subject's tenant when it names one; 0 or EMSGSIZE. */
static int
admin_path_of(
	const char *admin_path,
	const char *subject,
	char *path,
	size_t size)
{
	const char *rest;
	size_t length;
	int tenant;
	int differs;
	int written;

	/* Finds whether the path starts with the segment a tenant replaces. */
	length = strlen(AC_ADMIN_ANY_TENANT);
	differs = strncmp(admin_path, AC_ADMIN_ANY_TENANT, length);
	tenant = subject_names_tenant(subject);

	/* Puts the tenant in its place, or copies the path as the table has it. */
	if (differs == 0 && tenant != 0) {
		rest = admin_path + length;
		written = snprintf(path, size, "/%.*s%s", (int)AC_TENANT_LEN, subject, rest);
	} else {
		written = snprintf(path, size, "%s", admin_path);
	}
	if (written < 0 || (size_t)written >= size)
		return EMSGSIZE;

	/* Succeeded: the path is written. */
	return 0;
}

/* Reports whether subject starts with a 36-character tenant number and '.'. */
static int
subject_names_tenant(
	const char *subject)
{
	size_t safe;

	/* An account not yet known names no tenant. */
	if (subject == NULL)
		return 0;

	/* Counts the hexadecimal and '-' characters in front of the '.'. */
	safe = strspn(subject, "0123456789abcdefABCDEF-");
	if (safe != AC_TENANT_LEN)
		return 0;
	if (subject[safe] != '.')
		return 0;

	/* Succeeded: the subject names its tenant. */
	return 1;
}

/* Finds text in a refusal table and reports its result; 1 found, 0 not. */
static int
refusal_find(
	const struct ac_refusal *table,
	size_t count,
	const char *text,
	unsigned *result)
{
	size_t index;
	int differs;

	/* Compares the whole text with every entry. */
	for (index = 0U; index < count; index++) {
		differs = strcmp(table[index].text, text);
		if (differs == 0) {
			*result = table[index].result;
			return 1;
		}
	}

	/* Not in the table. */
	return 0;
}

/* Turns a form encoder's error into the size or memory error a URL builder reports. */
static int
form_error(
	int error)
{
	/* A form past its limit is a URL too long. */
	if (error == ENOSPC)
		return EMSGSIZE;

	/* Reports any other error unchanged. */
	return error;
}

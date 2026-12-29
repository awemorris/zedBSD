/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OAuth 2.0 form encoding, JSON reply parsing, refresh error classification,
 * the refresh exchange and the code exchange of a sign-in (oauth.h).
 *
 * Every secret-bearing buffer (the encoded form, the JSON tree's strings and
 * keys, and any partial grant) is wiped with pk_crypto_wipe before release.
 * Logs carry only the service number, HTTP status code and validated error
 * word or AADSTS code, never tokens, secrets or free-form error descriptions.
 */

#include "oauth.h"
#include "authorize.h"
#include "protocol.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

#include <keiland/keiland_online_account.h>

/* Maximum encoded form body size (matches one protocol frame). */
#define AC_FORM_MAX		65536U

/* Maximum number of top-level keys accepted in an OAuth JSON reply. */
#define AC_JSON_KEYS_MAX	512U

/* Maximum validated length of an OAuth error word. */
#define AC_ERROR_WORD_MAX	64U

/* Maximum digits accepted after "AADSTS" in error_description. */
#define AC_AADSTS_DIGITS_MAX	16U

static void classify_refused_exchange(const struct ac_response *response, struct ac_failure *failure);
static int form_reserve(struct ac_form *form, size_t extra);
static int form_append_char(struct ac_form *form, char ch);
static int form_append_encoded(struct ac_form *form, const char *text);
static int is_unreserved(unsigned char byte);
static int ascii_lower(int ch);
static int text_valid_utf8(const char *text, size_t length);
static void wipe_json_tree(struct mj_value *value);
static int parse_expires_number(const char *text, uint32_t *out_expires);
static unsigned clamp_retry_after(unsigned value, unsigned fallback);
static int scopes_contain_word(const char *scopes, const char *word);
static int build_refresh_scopes(const char *scopes, char *out, size_t size);

/*
 * Appends one application/x-www-form-urlencoded field to form.
 *
 * Returns 0 on success, or EINVAL/ENOSPC/ENOMEM (marking form->failed).
 */
int
ac_form_add(
	struct ac_form *form,
	const char *name,
	const char *value)
{
	int error;

	/* Refuses missing inputs or an already failed form. */
	if (form == NULL || name == NULL || value == NULL)
		return EINVAL;
	if (form->failed != 0)
		return EINVAL;

	/* Inserts '&' between consecutive fields. */
	if (form->length > 0U) {
		error = form_append_char(form, '&');
		if (error != 0) {
			form->failed = 1;
			return error;
		}
	}

	/* Appends encoded name, '=', and encoded value. */
	error = form_append_encoded(form, name);
	if (error != 0) {
		form->failed = 1;
		return error;
	}
	error = form_append_char(form, '=');
	if (error != 0) {
		form->failed = 1;
		return error;
	}
	error = form_append_encoded(form, value);
	if (error != 0) {
		form->failed = 1;
		return error;
	}

	/* Succeeded: field appended and NUL-terminated. */
	return 0;
}

/*
 * Wipes and frees the encoded form body.
 */
void
ac_form_free(
	struct ac_form *form)
{
	/* Ignores a missing form. */
	if (form == NULL)
		return;

	/* Wipes the whole allocated capacity before freeing. */
	if (form->bytes != NULL) {
		pk_crypto_wipe(form->bytes, form->capacity);
		free(form->bytes);
	}

	/* Clears the form state. */
	pk_crypto_wipe(form, sizeof(*form));
}

/*
 * Reports whether text is a valid OAuth error code.
 *
 * A valid code is 1 to 64 ASCII letters, digits or '_', and is safe to keep
 * and to log.
 */
int
ac_error_word_valid(
	const char *text,
	size_t length)
{
	size_t index;
	unsigned char byte;

	/* Enforces length bounds. */
	if (length == 0U || length > AC_ERROR_WORD_MAX)
		return 0;

	/* Checks each byte is ASCII alphanumeric or underscore. */
	for (index = 0U; index < length; index++) {
		byte = (unsigned char)text[index];
		if (byte >= 'A' && byte <= 'Z')
			continue;
		if (byte >= 'a' && byte <= 'z')
			continue;
		if (byte >= '0' && byte <= '9')
			continue;
		if (byte == '_')
			continue;
		return 0;
	}

	/* Succeeded: error word is safe to inspect and log. */
	return 1;
}

/*
 * Reads the service's numbered code out of an error description.
 *
 * Only "AADSTS" and the digits after it are copied; no other character of the
 * description leaves this function.  Returns 1 when a code is found, 0 when
 * there is none.
 */
int
ac_aadsts_read(
	const char *description,
	char out[129])
{
	const char *cursor;
	size_t digits;
	int match;

	/* Walks description looking for "AADSTS" followed by at least one ASCII digit. */
	for (cursor = description; *cursor != '\0'; cursor++) {
		if (*cursor != 'A')
			continue;
		match = strncmp(cursor, "AADSTS", 6U);
		if (match != 0)
			continue;
		digits = 0U;
		while (cursor[6U + digits] >= '0' &&
		       cursor[6U + digits] <= '9' &&
		       digits < AC_AADSTS_DIGITS_MAX)
			digits++;
		if (digits == 0U)
			continue;
		memcpy(out, cursor, 6U + digits);
		out[6U + digits] = '\0';
		return 1;
	}

	/* Reports that no AADSTS code appeared. */
	return 0;
}

/*
 * Reads one JSON object from memory.
 *
 * The top-level value must be an object whose member names do not repeat.
 * Returns 0 with the tree, which ac_json_free releases, EINVAL or ENOMEM.
 */
int
ac_json_read(
	const char *body,
	size_t length,
	struct mj_value **out_root)
{
	struct mj_value *root;
	struct mj_value *first;
	struct mj_value *second;
	FILE *stream;
	size_t key_count;
	int differs;
	int error;

	/* Opens the body in memory without touching the filesystem. */
	stream = fmemopen((void *)body, length, "r");
	if (stream == NULL)
		return errno;
	root = NULL;
	error = mj_read(stream, &root);
	(void)fclose(stream);
	if (error != 0)
		return error;

	/* Requires a top-level JSON object. */
	if (root == NULL || root->type != MJ_OBJECT) {
		ac_json_free(root);
		return EINVAL;
	}

	/* Rejects excessive key counts and any duplicate top-level key name. */
	key_count = 0U;
	for (first = root->child; first != NULL; first = first->next) {
		key_count++;
		if (key_count > AC_JSON_KEYS_MAX || first->key == NULL) {
			ac_json_free(root);
			return EINVAL;
		}
		for (second = first->next; second != NULL; second = second->next) {
			if (second->key == NULL) {
				ac_json_free(root);
				return EINVAL;
			}
			differs = strcmp(first->key, second->key);
			if (differs == 0) {
				ac_json_free(root);
				return EINVAL;
			}
		}
	}

	/* Succeeded: caller owns the validated JSON object. */
	*out_root = root;
	return 0;
}

/*
 * Wipes every string of a JSON tree and frees it.
 */
void
ac_json_free(
	struct mj_value *root)
{
	/* Ignores a missing tree. */
	if (root == NULL)
		return;

	/* Wipes the strings before the allocator takes the memory back. */
	wipe_json_tree(root);
	mj_free(root);
}

/*
 * Copies one member of an object that is text.
 *
 * Returns 0, ENOENT when the member is absent, null or empty, or EINVAL when it
 * is not text, holds a control character or does not fit.
 */
int
ac_json_text(
	struct mj_value *root,
	const char *key,
	char *text,
	size_t size)
{
	struct mj_value *item;
	size_t length;
	int differs;
	int valid;

	/* Finds the member; a null one counts as absent. */
	item = mj_get(root, key);
	if (item == NULL || item->text == NULL)
		return ENOENT;
	differs = 1;
	if (item->type == MJ_LITERAL)
		differs = strcmp(item->text, "null");
	if (differs == 0)
		return ENOENT;

	/* Accepts plain text that fits. */
	if (item->type != MJ_STRING)
		return EINVAL;
	length = strlen(item->text);
	if (length == 0U)
		return ENOENT;
	valid = text_valid_utf8(item->text, length);
	if (length >= size || valid == 0)
		return EINVAL;
	memcpy(text, item->text, length + 1U);

	/* Succeeded: the text is copied. */
	return 0;
}

/*
 * Compares two ASCII texts without case sensitivity.
 *
 * Returns 1 when they are the same and 0 otherwise.
 */
int
ac_text_equal_ci(
	const char *left,
	const char *right)
{
	size_t index;
	int left_ch;
	int right_ch;

	/* Walks both strings together until NUL or mismatch. */
	for (index = 0U; left[index] != '\0' && right[index] != '\0'; index++) {
		left_ch = ascii_lower((unsigned char)left[index]);
		right_ch = ascii_lower((unsigned char)right[index]);
		if (left_ch != right_ch)
			return 0;
	}
	if (left[index] != '\0' || right[index] != '\0')
		return 0;

	/* Succeeded: strings match. */
	return 1;
}

/*
 * Parses an OAuth 2.0 JSON token reply into grant.
 *
 * Enforces a JSON object without duplicate top-level keys, a non-empty
 * access_token, a case-insensitive "bearer" token_type, valid UTF-8 without
 * control characters on extracted strings, and expires_in clamped into
 * 60..86400 seconds (default 3600 when absent).  Returns 0 or EINVAL/ENOMEM.
 */
int
ac_grant_parse(
	const char *body,
	size_t length,
	struct ac_grant *grant)
{
	struct mj_value *root;
	struct mj_value *item;
	size_t text_length;
	int matched;
	int valid;
	int error;

	/* Refuses missing inputs or an out-of-range body. */
	if (grant == NULL)
		return EINVAL;
	memset(grant, 0, sizeof(*grant));
	if (body == NULL || length == 0U || length > AC_HTTPS_BODY_MAX)
		return EINVAL;

	/* Parses the JSON object in memory and rejects duplicate top-level keys. */
	root = NULL;
	error = ac_json_read(body, length, &root);
	if (error != 0)
		return error;

	/* Extracts and checks required access_token. */
	item = mj_get(root, "access_token");
	if (item == NULL || item->type != MJ_STRING || item->text == NULL) {
		error = EINVAL;
		goto done;
	}
	text_length = strlen(item->text);
	valid = text_valid_utf8(item->text, text_length);
	if (text_length == 0U || text_length >= sizeof(grant->access) || valid == 0) {
		error = EINVAL;
		goto done;
	}
	memcpy(grant->access, item->text, text_length + 1U);

	/* Extracts and checks required token_type (case-insensitive "bearer"). */
	item = mj_get(root, "token_type");
	if (item == NULL || item->type != MJ_STRING || item->text == NULL) {
		error = EINVAL;
		goto done;
	}
	matched = ac_text_equal_ci(item->text, "bearer");
	if (matched == 0) {
		error = EINVAL;
		goto done;
	}

	/* Extracts optional expires_in (default 3600, clamped to 60..86400). */
	grant->expires = AC_EXPIRES_DEFAULT;
	item = mj_get(root, "expires_in");
	if (item != NULL) {
		if (item->type != MJ_NUMBER || item->text == NULL) {
			error = EINVAL;
			goto done;
		}
		error = parse_expires_number(item->text, &grant->expires);
		if (error != 0)
			goto done;
	}

	/* Extracts optional refresh_token when present. */
	item = mj_get(root, "refresh_token");
	if (item != NULL) {
		if (item->type != MJ_STRING || item->text == NULL) {
			error = EINVAL;
			goto done;
		}
		text_length = strlen(item->text);
		valid = text_valid_utf8(item->text, text_length);
		if (text_length >= sizeof(grant->refresh) || valid == 0) {
			error = EINVAL;
			goto done;
		}
		if (text_length > 0U)
			memcpy(grant->refresh, item->text, text_length + 1U);
	}

	/* Extracts optional scope when present. */
	item = mj_get(root, "scope");
	if (item != NULL) {
		if (item->type != MJ_STRING || item->text == NULL) {
			error = EINVAL;
			goto done;
		}
		text_length = strlen(item->text);
		valid = text_valid_utf8(item->text, text_length);
		if (text_length >= sizeof(grant->scopes) || valid == 0) {
			error = EINVAL;
			goto done;
		}
		memcpy(grant->scopes, item->text, text_length + 1U);
	}

	/* Extracts optional id_token when present. */
	item = mj_get(root, "id_token");
	if (item != NULL) {
		if (item->type != MJ_STRING || item->text == NULL) {
			error = EINVAL;
			goto done;
		}
		text_length = strlen(item->text);
		valid = text_valid_utf8(item->text, text_length);
		if (text_length >= sizeof(grant->id_token) || valid == 0) {
			error = EINVAL;
			goto done;
		}
		memcpy(grant->id_token, item->text, text_length + 1U);
	}

	error = 0;

done:
	/* Wipes every JSON string before freeing the AST. */
	ac_json_free(root);
	if (error != 0) {
		pk_crypto_wipe(grant, sizeof(*grant));
		return error;
	}

	/* Succeeded: grant holds the validated token reply. */
	return 0;
}

/*
 * Classifies a failed token refresh from either a transport/HTTP error code
 * or a completed HTTP response.
 *
 * Sets failure->result, failure->retry_after, failure->forget, failure->detail
 * (validated error word or AADSTS code only) and failure->claims (when valid
 * and within 4096 bytes).
 */
void
ac_refresh_classify(
	int transport,
	const struct ac_response *response,
	struct ac_failure *failure)
{
	char error_word[AC_ERROR_WORD_MAX + 1U];
	char aadsts[129];
	struct mj_value *root;
	struct mj_value *item;
	size_t length;
	int status;
	int parsed;
	int valid;
	int found_aadsts;
	int differs;

	/* Ignores a missing output structure. */
	if (failure == NULL)
		return;

	/* Clears the output before classification. */
	memset(failure, 0, sizeof(*failure));

	/* Distinguishes HTTP framing/limit errors (SERVER) from transport/TLS/timeout errors (OFFLINE). */
	if (transport != 0) {
		if (transport == EPROTO || transport == EMSGSIZE) {
			failure->result = KL_ONLINE_SERVER;
			failure->retry_after = 600U;
			return;
		}
		failure->result = KL_ONLINE_OFFLINE;
		return;
	}

	/* Treats a missing response with transport == 0 as a server error. */
	if (response == NULL) {
		failure->result = KL_ONLINE_SERVER;
		failure->retry_after = 600U;
		return;
	}

	/* Extracts error word, optional AADSTS code and optional claims from 4xx/5xx JSON replies. */
	status = response->status;
	error_word[0] = '\0';
	aadsts[0] = '\0';
	found_aadsts = 0;
	if (status >= 400 && status <= 599 &&
	    response->body != NULL &&
	    response->length > 0U &&
	    response->length <= AC_HTTPS_BODY_MAX) {
		root = NULL;
		parsed = ac_json_read(response->body, response->length, &root);
		if (parsed == 0) {
			/* Validates the OAuth error word (ASCII letters, digits and '_', up to 64 bytes). */
			item = mj_get(root, "error");
			if (item != NULL && item->type == MJ_STRING && item->text != NULL) {
				length = strlen(item->text);
				valid = ac_error_word_valid(item->text, length);
				if (valid != 0)
					memcpy(error_word, item->text, length + 1U);
			}

			/* Scans error_description solely for an AADSTS numeric code; no other character is kept. */
			item = mj_get(root, "error_description");
			if (item != NULL && item->type == MJ_STRING && item->text != NULL)
				found_aadsts = ac_aadsts_read(item->text, aadsts);

			/* Keeps claims up to 4096 bytes regardless of error word, discarding oversized or invalid ones. */
			item = mj_get(root, "claims");
			if (item != NULL && item->type == MJ_STRING && item->text != NULL) {
				length = strlen(item->text);
				valid = text_valid_utf8(item->text, length);
				if (length > 0U && length <= ACP_CLAIMS_MAX && valid != 0)
					memcpy(failure->claims, item->text, length + 1U);
			}

			ac_json_free(root);
		}
	}

	/* Records AADSTS code if found, otherwise the validated error word. */
	if (found_aadsts != 0)
		memcpy(failure->detail, aadsts, strlen(aadsts) + 1U);
	else if (error_word[0] != '\0')
		memcpy(failure->detail, error_word, strlen(error_word) + 1U);

	/* 429 and 5xx ask the client to back off using Retry-After (default 60s). */
	if (status == 429 || (status >= 500 && status <= 599)) {
		failure->result = KL_ONLINE_SERVER;
		failure->retry_after = clamp_retry_after(response->retry_after, 60U);
		return;
	}

	/* Explicit transient OAuth errors back off using Retry-After (default 60s). */
	differs = strcmp(error_word, "temporarily_unavailable");
	if (differs == 0) {
		failure->result = KL_ONLINE_SERVER;
		failure->retry_after = clamp_retry_after(response->retry_after, 60U);
		return;
	}
	differs = strcmp(error_word, "server_error");
	if (differs == 0) {
		failure->result = KL_ONLINE_SERVER;
		failure->retry_after = clamp_retry_after(response->retry_after, 60U);
		return;
	}

	/* 4xx OAuth token errors that require signing in again. */
	if (status >= 400 && status <= 499) {
		differs = strcmp(error_word, "invalid_grant");
		if (differs == 0) {
			failure->result = KL_ONLINE_SIGN_IN;
			failure->forget = 1;
			return;
		}
		differs = strcmp(error_word, "interaction_required");
		if (differs == 0) {
			failure->result = KL_ONLINE_SIGN_IN;
			failure->forget = 0;
			return;
		}
		differs = strcmp(error_word, "login_required");
		if (differs == 0) {
			failure->result = KL_ONLINE_SIGN_IN;
			failure->forget = 0;
			return;
		}
		differs = strcmp(error_word, "consent_required");
		if (differs == 0) {
			failure->result = KL_ONLINE_SIGN_IN;
			failure->forget = 0;
			return;
		}
	}

	/* Configuration errors, other 4xx, redirects (3xx) and unreadable 2xx replies wait 600s. */
	failure->result = KL_ONLINE_SERVER;
	failure->retry_after = 600U;
}

/*
 * Performs one OAuth 2.0 refresh_token grant exchange against provider->token.
 *
 * Returns 0 with grant filled on success, or non-zero with failure filled on
 * failure.  Logs only the service number, HTTP status and validated error word
 * or AADSTS code, never tokens or response bodies.
 */
int
ac_refresh_exchange(
	const struct ac_provider *provider,
	const struct ac_client *client,
	const char *refresh_token,
	const char *scopes,
	struct ac_grant *grant,
	struct ac_failure *failure)
{
	struct ac_form form;
	struct ac_response response;
	char refresh_scopes[ACP_SCOPES_MAX + 32U];
	int transport;
	int is_json;
	int error;

	/* Refuses missing inputs. */
	if (provider == NULL || client == NULL || refresh_token == NULL || grant == NULL || failure == NULL)
		return EINVAL;

	/* Clears outputs and builds the application/x-www-form-urlencoded request body. */
	memset(grant, 0, sizeof(*grant));
	memset(failure, 0, sizeof(*failure));
	memset(&form, 0, sizeof(form));
	error = ac_form_add(&form, "grant_type", "refresh_token");
	if (error == 0)
		error = ac_form_add(&form, "client_id", client->id);
	if (error == 0)
		error = ac_form_add(&form, "refresh_token", refresh_token);

	/* Sends client_secret only for providers that take one and when configured. */
	if (error == 0 && provider->send_secret != 0 && client->secret[0] != '\0')
		error = ac_form_add(&form, "client_secret", client->secret);

	/* Sends scope with offline_access ensured only for providers that require scope on refresh. */
	if (error == 0 && provider->scope_in_refresh != 0) {
		error = build_refresh_scopes(scopes, refresh_scopes, sizeof(refresh_scopes));
		if (error == 0)
			error = ac_form_add(&form, "scope", refresh_scopes);
		pk_crypto_wipe(refresh_scopes, sizeof(refresh_scopes));
	}
	if (error != 0) {
		ac_form_free(&form);
		failure->result = KL_ONLINE_FAILED;
		return error;
	}

	/* Executes the HTTPS POST and immediately wipes the form carrying the refresh token. */
	memset(&response, 0, sizeof(response));
	transport = ac_https_exchange(&provider->token, "POST", NULL, NULL, form.bytes, form.length, &response);
	ac_form_free(&form);

	/* Parses a 2xx JSON response into grant. */
	if (transport == 0 && response.status >= 200 && response.status <= 299) {
		is_json = ac_text_equal_ci(response.type, "application/json");
		if (is_json != 0) {
			error = ac_grant_parse(response.body, response.length, grant);
			if (error == 0) {
				ac_response_free(&response);
				return 0;
			}
		}

		/* A 2xx reply that is not valid JSON or lacks access_token is a server failure. */
		failure->result = KL_ONLINE_SERVER;
		failure->retry_after = 600U;
		syslog(LOG_WARNING, "refresh for service %u failed: HTTP %d (invalid reply)", provider->service, response.status);
		ac_response_free(&response);
		return EPROTO;
	}

	/* Classifies transport errors and non-2xx responses. */
	if (transport != 0) {
		ac_refresh_classify(transport, NULL, failure);
		syslog(LOG_WARNING, "refresh for service %u failed: transport error", provider->service);
	} else {
		ac_refresh_classify(0, &response, failure);
		if (failure->detail[0] != '\0')
			syslog(LOG_WARNING, "refresh for service %u failed: HTTP %d (%s)", provider->service, response.status, failure->detail);
		else
			syslog(LOG_WARNING, "refresh for service %u failed: HTTP %d", provider->service, response.status);
	}
	ac_response_free(&response);

	/* Reports the failure to the caller. */
	if (transport != 0)
		return transport;
	return EPROTO;
}

/*
 * Exchanges the code of one sign-in for tokens (RFC 6749 section 4.1.3, with
 * the PKCE verifier of RFC 7636).
 *
 * Returns 0 with grant filled, which holds a refresh token and an id_token.
 * On failure returns an errno value with failure filled and grant empty.  Logs
 * only the service number, HTTP status and the error word or numbered code,
 * never the code, a token or a response body.
 */
int
ac_code_exchange(
	const struct ac_provider *provider,
	const struct ac_client *client,
	const char *code,
	const char *verifier,
	const char *redirect_uri,
	struct ac_grant *grant,
	struct ac_failure *failure)
{
	struct ac_form form;
	struct ac_response response;
	int transport;
	int status;
	int is_json;
	int error;

	/* Refuses missing inputs. */
	if (provider == NULL || client == NULL || code == NULL || verifier == NULL ||
	    redirect_uri == NULL || grant == NULL || failure == NULL)
		return EINVAL;

	/* Clears outputs and builds the request body; no scope is sent. */
	memset(grant, 0, sizeof(*grant));
	memset(failure, 0, sizeof(*failure));
	memset(&form, 0, sizeof(form));
	error = ac_form_add(&form, "grant_type", "authorization_code");
	if (error == 0)
		error = ac_form_add(&form, "client_id", client->id);
	if (error == 0)
		error = ac_form_add(&form, "code", code);
	if (error == 0)
		error = ac_form_add(&form, "redirect_uri", redirect_uri);
	if (error == 0)
		error = ac_form_add(&form, "code_verifier", verifier);
	if (error == 0 && provider->send_secret != 0 && client->secret[0] != '\0')
		error = ac_form_add(&form, "client_secret", client->secret);
	if (error != 0) {
		ac_form_free(&form);
		failure->result = KL_ONLINE_FAILED;
		return error;
	}

	/* Posts the form and wipes it with the code and verifier it carries. */
	memset(&response, 0, sizeof(response));
	transport = ac_https_exchange(&provider->token, "POST", NULL, NULL, form.bytes, form.length, &response);
	ac_form_free(&form);
	if (transport != 0) {
		ac_refresh_classify(transport, NULL, failure);
		status = 0;
		error = transport;
		goto failed;
	}

	/* A 2xx reply has to be JSON that holds what an account needs. */
	status = response.status;
	error = EPROTO;
	if (status >= 200 && status <= 299) {
		is_json = ac_text_equal_ci(response.type, "application/json");
		if (is_json != 0) {
			error = ac_grant_parse(response.body, response.length, grant);
			if (error == 0 && grant->refresh[0] != '\0' && grant->id_token[0] != '\0') {
				ac_response_free(&response);
				return 0;
			}
			if (error == 0) {
				failure->result = KL_ONLINE_FAILED;
				error = EPROTO;
				goto failed;
			}
		}
		failure->result = KL_ONLINE_SERVER;
		failure->retry_after = 600U;
		error = EPROTO;
		goto failed;
	}

	/* A refusal of the sign-in is classified as one; the rest wait for the server. */
	if (status >= 400 && status <= 499 && status != 429)
		classify_refused_exchange(&response, failure);
	else
		ac_refresh_classify(0, &response, failure);
	error = EPROTO;

failed:
	/* Nothing of a refused sign-in is kept, and only the detail is logged. */
	pk_crypto_wipe(failure->claims, sizeof(failure->claims));
	failure->forget = 0;
	if (failure->detail[0] != '\0')
		syslog(LOG_WARNING, "sign-in for service %u failed: HTTP %d (%s)", provider->service, status, failure->detail);
	else
		syslog(LOG_WARNING, "sign-in for service %u failed: HTTP %d", provider->service, status);
	pk_crypto_wipe(grant, sizeof(*grant));
	ac_response_free(&response);
	return error;
}

/* Classifies a 4xx reply to a code exchange from its error word and description. */
static void
classify_refused_exchange(
	const struct ac_response *response,
	struct ac_failure *failure)
{
	struct mj_value *root;
	struct mj_value *item;
	const char *word;
	const char *description;
	int error;

	/* A reply that is not one JSON object says nothing. */
	root = NULL;
	error = EINVAL;
	if (response->body != NULL && response->length > 0U && response->length <= AC_HTTPS_BODY_MAX)
		error = ac_json_read(response->body, response->length, &root);
	if (error != 0) {
		ac_sign_in_classify(NULL, NULL, failure);
		return;
	}

	/* Takes the word and the description; the description has line breaks. */
	word = NULL;
	item = mj_get(root, "error");
	if (item != NULL && item->type == MJ_STRING)
		word = item->text;
	description = NULL;
	item = mj_get(root, "error_description");
	if (item != NULL && item->type == MJ_STRING)
		description = item->text;
	ac_sign_in_classify(word, description, failure);
	ac_json_free(root);
}

/* Grows form->bytes so extra more bytes plus NUL fit, wiping any replaced allocation. */
static int
form_reserve(
	struct ac_form *form,
	size_t extra)
{
	char *grown;
	size_t need;
	size_t next;

	/* Refuses lengths past the maximum form size. */
	if (extra > AC_FORM_MAX || form->length > AC_FORM_MAX - extra)
		return ENOSPC;
	need = form->length + extra + 1U;
	if (need <= form->capacity)
		return 0;

	/* Doubles capacity up to AC_FORM_MAX + 1. */
	next = form->capacity;
	if (next < 256U)
		next = 256U;
	while (next < need) {
		if (next > (AC_FORM_MAX + 1U) / 2U) {
			next = AC_FORM_MAX + 1U;
			break;
		}
		next *= 2U;
	}
	grown = malloc(next);
	if (grown == NULL)
		return ENOMEM;

	/* Moves existing bytes and wipes the old buffer before freeing it. */
	if (form->bytes != NULL) {
		memcpy(grown, form->bytes, form->length);
		pk_crypto_wipe(form->bytes, form->capacity);
		free(form->bytes);
	}
	grown[form->length] = '\0';
	form->bytes = grown;
	form->capacity = next;

	/* Succeeded: capacity reserved. */
	return 0;
}

/* Appends one raw byte to form and maintains the trailing NUL. */
static int
form_append_char(
	struct ac_form *form,
	char ch)
{
	int error;

	/* Reserves one byte and writes it. */
	error = form_reserve(form, 1U);
	if (error != 0)
		return error;
	form->bytes[form->length] = ch;
	form->length++;
	form->bytes[form->length] = '\0';

	/* Succeeded: byte appended. */
	return 0;
}

/* Appends text percent-encoded using RFC 3986 unreserved characters. */
static int
form_append_encoded(
	struct ac_form *form,
	const char *text)
{
	static const char hex[] = "0123456789ABCDEF";
	const unsigned char *cursor;
	unsigned char byte;
	int plain;
	int error;

	/* Encodes each byte in turn. */
	for (cursor = (const unsigned char *)text; *cursor != '\0'; cursor++) {
		byte = *cursor;
		plain = is_unreserved(byte);
		if (plain != 0) {
			error = form_append_char(form, (char)byte);
			if (error != 0)
				return error;
			continue;
		}
		error = form_reserve(form, 3U);
		if (error != 0)
			return error;
		form->bytes[form->length] = '%';
		form->bytes[form->length + 1U] = hex[(byte >> 4) & 0x0fU];
		form->bytes[form->length + 2U] = hex[byte & 0x0fU];
		form->length += 3U;
		form->bytes[form->length] = '\0';
	}

	/* Succeeded: text appended. */
	return 0;
}

/* Reports whether byte is an RFC 3986 unreserved character. */
static int
is_unreserved(
	unsigned char byte)
{
	/* ASCII letters, digits and "-._~". */
	if (byte >= 'A' && byte <= 'Z')
		return 1;
	if (byte >= 'a' && byte <= 'z')
		return 1;
	if (byte >= '0' && byte <= '9')
		return 1;
	if (byte == '-' || byte == '.' || byte == '_' || byte == '~')
		return 1;

	/* Needs percent-encoding. */
	return 0;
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

/* Checks that text is valid UTF-8 with no NUL or C0/C1 control character (matching protocol.c). */
static int
text_valid_utf8(
	const char *text,
	size_t length)
{
	const unsigned char *data;
	size_t i;
	size_t k;
	size_t need;
	uint32_t code;
	uint32_t smallest;
	unsigned char byte;

	/* Validates every UTF-8 scalar and rejects control ranges. */
	data = (const unsigned char *)text;
	i = 0U;
	while (i < length) {
		byte = data[i];
		if (byte < 0x80U) {
			if (byte < 0x20U || byte == 0x7fU)
				return 0;
			i++;
			continue;
		}
		if (byte >= 0xc2U && byte <= 0xdfU) {
			need = 1U;
			code = byte & 0x1fU;
			smallest = 0x80U;
		} else if (byte >= 0xe0U && byte <= 0xefU) {
			need = 2U;
			code = byte & 0x0fU;
			smallest = 0x800U;
		} else if (byte >= 0xf0U && byte <= 0xf4U) {
			need = 3U;
			code = byte & 0x07U;
			smallest = 0x10000U;
		} else {
			return 0;
		}
		if (need > length - i - 1U)
			return 0;
		for (k = 1U; k <= need; k++) {
			byte = data[i + k];
			if ((byte & 0xc0U) != 0x80U)
				return 0;
			code = (code << 6) | (byte & 0x3fU);
		}
		if (code < smallest || code > 0x10ffffU)
			return 0;
		if ((code >= 0xd800U && code <= 0xdfffU) || code <= 0x9fU)
			return 0;
		i += need + 1U;
	}

	/* Succeeded: plain UTF-8 without controls. */
	return 1;
}

/* Recursively wipes every string and key owned by a JSON tree before mj_free releases it. */
static void
wipe_json_tree(
	struct mj_value *value)
{
	struct mj_value *cursor;

	/* Walks siblings and children. */
	for (cursor = value; cursor != NULL; cursor = cursor->next) {
		if (cursor->child != NULL)
			wipe_json_tree(cursor->child);
		if (cursor->key != NULL)
			pk_crypto_wipe(cursor->key, strlen(cursor->key));
		if (cursor->text != NULL)
			pk_crypto_wipe(cursor->text, strlen(cursor->text));
	}
}

/* Parses a JSON integer for expires_in and clamps it into AC_EXPIRES_MIN..AC_EXPIRES_MAX. */
static int
parse_expires_number(
	const char *text,
	uint32_t *out_expires)
{
	const char *cursor;
	uint32_t value;
	unsigned digit;
	int negative;

	/* Rejects empty or malformed numeric text. */
	if (text == NULL || text[0] == '\0')
		return EINVAL;
	cursor = text;
	negative = 0;
	if (*cursor == '-') {
		negative = 1;
		cursor++;
	}
	if (*cursor < '0' || *cursor > '9')
		return EINVAL;

	/* Requires integer digits only (no decimal point or exponent) and clamps smoothly. */
	value = 0U;
	for (; *cursor != '\0'; cursor++) {
		if (*cursor < '0' || *cursor > '9')
			return EINVAL;
		digit = (unsigned)(*cursor - '0');
		if (negative == 0) {
			if (value > (AC_EXPIRES_MAX - digit) / 10U)
				value = AC_EXPIRES_MAX;
			else
				value = value * 10U + digit;
		}
	}
	if (negative != 0 || value < AC_EXPIRES_MIN)
		value = AC_EXPIRES_MIN;
	if (value > AC_EXPIRES_MAX)
		value = AC_EXPIRES_MAX;
	*out_expires = value;

	/* Succeeded: clamped lifetime computed. */
	return 0;
}

/* Clamps a Retry-After value into ACP_RETRY_AFTER_MIN..ACP_RETRY_AFTER_MAX, using fallback when 0. */
static unsigned
clamp_retry_after(
	unsigned value,
	unsigned fallback)
{
	/* Substitutes the default when the server omitted Retry-After. */
	if (value == 0U)
		return fallback;
	if (value < ACP_RETRY_AFTER_MIN)
		return ACP_RETRY_AFTER_MIN;
	if (value > ACP_RETRY_AFTER_MAX)
		return ACP_RETRY_AFTER_MAX;

	/* Succeeded: clamped delay in seconds. */
	return value;
}

/* Reports whether a space-delimited scope string already contains word as an exact token. */
static int
scopes_contain_word(
	const char *scopes,
	const char *word)
{
	const char *cursor;
	const char *end;
	size_t word_length;
	int differs;

	/* Empty scope list contains no words. */
	if (scopes == NULL || scopes[0] == '\0')
		return 0;
	word_length = strlen(word);
	cursor = scopes;
	while (*cursor != '\0') {
		while (*cursor == ' ')
			cursor++;
		if (*cursor == '\0')
			break;
		end = cursor;
		while (*end != '\0' && *end != ' ')
			end++;
		if ((size_t)(end - cursor) == word_length) {
			differs = memcmp(cursor, word, word_length);
			if (differs == 0)
				return 1;
		}
		cursor = end;
	}

	/* Word not found. */
	return 0;
}

/* Builds the scope parameter for a refresh request, appending "offline_access" if absent. */
static int
build_refresh_scopes(
	const char *scopes,
	char *out,
	size_t size)
{
	const char *source;
	int present;
	int written;

	/* Uses empty string when scopes is NULL. */
	source = scopes;
	if (source == NULL)
		source = "";

	/* Keeps scopes unchanged when offline_access is already present. */
	present = scopes_contain_word(source, "offline_access");
	if (present != 0) {
		written = snprintf(out, size, "%s", source);
	} else if (source[0] == '\0') {
		written = snprintf(out, size, "offline_access");
	} else {
		written = snprintf(out, size, "%s offline_access", source);
	}
	if (written < 0 || (size_t)written >= size)
		return ENOSPC;

	/* Succeeded: refresh scope list ready. */
	return 0;
}

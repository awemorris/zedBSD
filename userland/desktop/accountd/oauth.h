/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OAuth 2.0 form encoding, token reply parsing, refresh error classification
 * and refresh token exchange for accountd's network workers.
 *
 * JSON token replies are parsed in memory with fmemopen and mj_read (never
 * written to a file); duplicate top-level keys are rejected, expires_in is
 * clamped into 60..86400 seconds (default 3600), and only the error word or an
 * AADSTS numeric code ever enters ac_failure.detail (no other text from
 * error_description is copied or logged).
 */

#ifndef ACCOUNTD_OAUTH_H
#define ACCOUNTD_OAUTH_H

#include "https.h"
#include "provider.h"
#include "userland/desktop/mediastorage/json.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bounds on token lifetimes accepted from a token endpoint. */
#define AC_EXPIRES_MIN		60U
#define AC_EXPIRES_DEFAULT	3600U
#define AC_EXPIRES_MAX		86400U

/*
 * Growable application/x-www-form-urlencoded request body.  Zero-initialize
 * before first use and wipe with ac_form_free when finished.
 */
struct ac_form {
	char *bytes;
	size_t length;
	size_t capacity;
	int failed;
};

/*
 * Tokens returned by an OAuth 2.0 token endpoint.  Wipe with pk_crypto_wipe
 * after use.
 */
struct ac_grant {
	char access[16385];
	char refresh[8193];
	char scopes[2048];
	char id_token[16385];
	uint32_t expires;
};

/*
 * Classified outcome of a failed OAuth 2.0 token request.  forget is 1 when
 * the server reported invalid_grant and the stored refresh token must be
 * erased alongside moving the account to KL_ONLINE_SIGN_IN.
 */
struct ac_failure {
	unsigned result;
	char detail[129];
	char claims[4097];
	unsigned retry_after;
	int forget;
};

/* Reads one JSON object whose names do not repeat; ac_json_free wipes and frees it.  0, EINVAL or ENOMEM. */
int ac_json_read(const char *body, size_t length, struct mj_value **root);

/* Wipes every string of a tree read by ac_json_read and frees it; NULL is fine. */
void ac_json_free(struct mj_value *root);

/* Copies one member that is text: 0; ENOENT when absent, null or empty; EINVAL when not plain text or too long. */
int ac_json_text(struct mj_value *root, const char *key, char *text, size_t size);

/* Compares two ASCII texts without case: 1 or 0. */
int ac_text_equal_ci(const char *left, const char *right);

/* Appends one percent-encoded name=value field to a form body; 0 or errno. */
int ac_form_add(struct ac_form *form, const char *name, const char *value);

/* Wipes and frees a form body. */
void ac_form_free(struct ac_form *form);

/* 1 with "AADSTS" and its digits from description, 0 when there is none. */
int ac_aadsts_read(const char *description, char out[129]);

/* 1 for 1 to 64 letters, digits or '_', 0 otherwise. */
int ac_error_word_valid(const char *text, size_t length);

/* Parses an OAuth 2.0 JSON token reply into grant; 0 or EINVAL/ENOMEM. */
int ac_grant_parse(const char *body, size_t length, struct ac_grant *grant);

/* Classifies a failed refresh exchange (transport error or HTTP response) into failure. */
void ac_refresh_classify(int transport, const struct ac_response *response, struct ac_failure *failure);

/* Performs one OAuth 2.0 refresh_token exchange, filling grant (0) or failure (non-zero). */
int ac_refresh_exchange(const struct ac_provider *provider, const struct ac_client *client, const char *refresh_token, const char *scopes, struct ac_grant *grant, struct ac_failure *failure);

/* Exchanges the code of one sign-in for tokens: 0 with grant, or an errno value with failure. */
int ac_code_exchange(const struct ac_provider *provider, const struct ac_client *client, const char *code, const char *verifier, const char *redirect_uri, struct ac_grant *grant, struct ac_failure *failure);

#ifdef __cplusplus
}
#endif

#endif

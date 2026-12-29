/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Resumable upload state (upload.h): identity of an upload, loading and saving
 * the open session through the engine's callbacks, and keeping the session URL
 * out of user-visible text.
 */

#include "userland/desktop/cloudsync/upload.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "userland/desktop/cloudsync/remote.h"
#include "userland/desktop/libonline/detail.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/session.h"

/*
 * Builds the text that names what one upload is for.
 *
 * parts are the adapter's own words (the kind of upload, the target and the
 * version it is opened against); the local file and the sent version are added
 * here.  Each string is written with its length so that no two different lists
 * give the same text.  The caller frees *identity.
 */
int
cl_upload_identity(
	const struct cl_send *send,
	const char *const *parts,
	size_t count,
	char **identity)
{
	struct stat status;
	char file[200];
	const char *version;
	const char *part;
	char *text;
	size_t need;
	size_t used;
	size_t index;
	int written;
	int failed;

	*identity = NULL;

	/* Identifies the local bytes by the file that holds them. */
	failed = fstat(send->source, &status);
	if (failed != 0)
		return errno;
	written = snprintf(file, sizeof(file), "%llu %llu %llu %lld %ld %llu %lld ",
			   (unsigned long long)status.st_dev,
			   (unsigned long long)status.st_ino,
			   (unsigned long long)status.st_size,
			   (long long)status.st_mtim.tv_sec,
			   (long)status.st_mtim.tv_nsec,
			   (unsigned long long)send->size,
			   (long long)send->modified);
	if (written < 0 || (size_t)written >= sizeof(file))
		return EOVERFLOW;

	/* Sizes the text for the file facts, the sent version and every part. */
	version = send->version != NULL ? send->version : "";
	need = strlen(file) + strlen(version) + 32U;
	for (index = 0U; index < count; index++) {
		part = parts[index] != NULL ? parts[index] : "";
		need += strlen(part) + 32U;
	}
	text = malloc(need);
	if (text == NULL)
		return ENOMEM;

	/* Appends each string behind its length. */
	written = snprintf(text, need, "%s%zu:%s", file, strlen(version), version);
	used = (size_t)written;
	for (index = 0U; index < count; index++) {
		part = parts[index] != NULL ? parts[index] : "";
		written = snprintf(text + used, need - used, "%zu:%s", strlen(part), part);
		used += (size_t)written;
	}

	*identity = text;

	/* Succeeded: the caller owns the identity. */
	return 0;
}

/*
 * Reads the saved session for this upload.
 *
 * Returns ENOENT when a new session has to be opened: nothing is saved, the
 * change asks to start over, the saved state is for another upload, or the
 * session is known to have expired.
 */
int
cl_upload_load(
	const struct cl_send *send,
	const char *identity,
	struct cl_upload *upload)
{
	struct mj_value *root;
	const char *url;
	const char *made_for;
	char *state;
	int64_t until;
	int64_t now;
	int matches;
	int error;

	memset(upload, 0, sizeof(*upload));

	/* A change that starts over never looks at an earlier session. */
	if (send->restart != 0 || send->saved == NULL)
		return ENOENT;

	/* Reads the stored text. */
	state = NULL;
	error = send->saved(send->context, &state);
	if (error != 0)
		return error;
	if (state == NULL)
		return ENOENT;

	/* A state that cannot be read is as good as none. */
	root = NULL;
	error = ol_json_parse(state, strlen(state), &root);
	free(state);
	if (error != 0)
		return ENOENT;

	/* Takes the URL only from a state made for exactly this upload. */
	url = ol_json_text(root, "url");
	made_for = ol_json_text(root, "for");
	matches = url != NULL && made_for != NULL && strcmp(made_for, identity) == 0;
	until = 0;
	error = ol_json_integer(root, "until", &until);
	if (error != 0)
		until = 0;
	now = (int64_t)time(NULL);
	if (matches == 0 || (until > 0 && until <= now)) {
		mj_free(root);
		return ENOENT;
	}

	upload->url = strdup(url);
	upload->until = until;
	mj_free(root);
	if (upload->url == NULL)
		return ENOMEM;

	/* Succeeded: the session may still be open at the service. */
	return 0;
}

/*
 * Stores the open session and how far the service has confirmed it.
 *
 * Returns 0 when the state is durable.
 */
int
cl_upload_save(
	const struct cl_send *send,
	const char *identity,
	const struct cl_upload *upload,
	uint64_t at)
{
	struct mj_value *root;
	char *text;
	size_t length;
	int error;

	if (send->save == NULL)
		return 0;

	/* Builds the small state object. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_text(root, "url", upload->url);
	if (error == 0)
		error = ol_json_set_integer(root, "until", upload->until);
	if (error == 0)
		error = ol_json_set_integer(root, "at", (int64_t)at);
	if (error == 0)
		error = ol_json_set_text(root, "for", identity);

	/* Writes it out and hands it to the engine's durable store. */
	text = NULL;
	length = 0U;
	if (error == 0)
		error = ol_json_write(root, &text, &length);
	mj_free(root);
	if (error != 0)
		return error;
	error = send->save(send->context, text);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the session will be found again. */
	return 0;
}

/*
 * Drops the saved session; an error leaves a state that is checked again later.
 */
void
cl_upload_forget(
	const struct cl_send *send)
{
	if (send->save != NULL)
		(void)send->save(send->context, NULL);
}

/*
 * Releases the URL held in upload.
 */
void
cl_upload_clear(
	struct cl_upload *upload)
{
	free(upload->url);
	memset(upload, 0, sizeof(*upload));
}

/*
 * Removes a session URL, its path and its query from the message text that the
 * engine may show to the user.
 */
void
cl_upload_hide(
	const char *url,
	struct ol_outcome *outcome)
{
	const char *secrets[3];
	const char *scheme;
	const char *path;
	const char *query;
	char text[sizeof(outcome->text)];
	size_t count;

	if (url == NULL || url[0] == '\0' || outcome->text[0] == '\0')
		return;

	/* Names the whole URL, then the parts a service could echo alone. */
	count = 0U;
	secrets[count++] = url;
	path = NULL;
	scheme = strstr(url, "://");
	if (scheme != NULL)
		path = strchr(scheme + 3, '/');
	if (path != NULL && path[1] != '\0')
		secrets[count++] = path;
	query = strchr(url, '?');
	if (query != NULL && query[1] != '\0')
		secrets[count++] = query + 1;

	/* The cleaner drops the whole message when a secret is in it. */
	ol_detail_clean(outcome->text, secrets, count, text, sizeof(text));
	memcpy(outcome->text, text, sizeof(outcome->text));
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changes Microsoft Graph makes to one message: struct mail_remote's read,
 * move, remove and where.
 *
 * Every request carries the head that keeps a message's id when it changes
 * folder (mg_call_begin), so a message moved is found again by the id the
 * table has.  A request that writes is never made again by the session: a cut
 * answer is OL_UNKNOWN, and change.c asks where the message is before it does
 * anything else.  A refusal's code is the service's own and no word of Mail's,
 * so it is told as "refused".
 */

#include "userland/desktop/mailsync/graph.h"

#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mailsync/graph-internal.h"
#include "userland/desktop/mailsync/graph-json.h"
#include "userland/desktop/mailsync/mailbox.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/* The most an answer to a write may hold when it goes to no file. */
#define WRITE_OUTPUT_MAX	(64ULL * 1024ULL * 1024ULL)

static int message_url(const struct mail_line *line, const char *id, const char *tail, char *url, size_t room);
static int object_text(const char *key, int type, const char *text, char **body, size_t *length);
static void write_call(struct mail_line *line, const char *url, const char *method, const char *body, size_t length, int output, struct ol_outcome *outcome);
static int write_refused_method(const struct ol_outcome *outcome);
static void outcome_word(struct ol_outcome *outcome);
static char *moved_id(const struct ol_outcome *outcome, const char *id);

/*
 * Marks a message read or unread (struct mail_remote's read).  The answer may
 * be the whole message; it is not kept.
 */
void
mg_read(
	struct mail_line *line,
	const char *stream,
	const char *id,
	int read,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	const char *value;
	char *body;
	size_t length;
	int output;
	int error;

	(void)stream;
	memset(outcome, 0, sizeof(*outcome));

	/* Writes the address and the body. */
	error = message_url(line, id, "", url, sizeof(url));
	if (error != 0) {
		outcome->kind = OL_REFUSED;
		outcome_word(outcome);
		return;
	}
	value = "false";
	if (read != 0)
		value = "true";
	error = object_text("isRead", MJ_LITERAL, value, &body, &length);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	/* The message the answer carries goes nowhere. */
	output = open("/dev/null", O_WRONLY | O_CLOEXEC);
	if (output < 0) {
		free(body);
		outcome->kind = OL_FAILED;
		return;
	}
	write_call(line, url, "PATCH", body, length, output, outcome);
	(void)close(output);
	free(body);
	ol_reply_clear(&outcome->reply);
	outcome_word(outcome);
}

/*
 * Moves a message into a folder (struct mail_remote's move).  *new_id is set
 * only when the answer names the message by another id.
 */
void
mg_move(
	struct mail_line *line,
	const char *stream,
	const char *id,
	const struct mb_folder *to,
	char **new_id,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char *body;
	size_t length;
	int error;

	(void)stream;
	*new_id = NULL;
	memset(outcome, 0, sizeof(*outcome));

	/* Writes the address and the folder to move into, by its id. */
	error = message_url(line, id, "/move", url, sizeof(url));
	if (error != 0) {
		outcome->kind = OL_REFUSED;
		outcome_word(outcome);
		return;
	}
	error = object_text("destinationId", MJ_STRING, to->id, &body, &length);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	/* The answer is the message as it now is. */
	write_call(line, url, "POST", body, length, -1, outcome);
	free(body);
	if (outcome->kind == OL_DONE)
		*new_id = moved_id(outcome, id);
	ol_reply_clear(&outcome->reply);
	outcome_word(outcome);
}

/*
 * Removes a message for good (struct mail_remote's remove).
 *
 * Graph takes no condition on either request, so a message another client
 * takes out of the trash after change.c asked where it is, and before this
 * request arrives, is removed all the same.
 */
void
mg_remove(
	struct mail_line *line,
	const char *stream,
	const char *id,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	int missing;
	int error;

	(void)stream;
	memset(outcome, 0, sizeof(*outcome));

	/* Past the recoverable items, where the account can. */
	error = message_url(line, id, "/permanentDelete", url, sizeof(url));
	if (error != 0) {
		outcome->kind = OL_REFUSED;
		outcome_word(outcome);
		return;
	}
	write_call(line, url, "POST", NULL, 0U, -1, outcome);
	ol_reply_clear(&outcome->reply);

	/* An account without that request deletes the plain way. */
	missing = write_refused_method(outcome);
	if (missing != 0) {
		error = message_url(line, id, "", url, sizeof(url));
		if (error != 0) {
			outcome->kind = OL_REFUSED;
			outcome_word(outcome);
			return;
		}
		memset(outcome, 0, sizeof(*outcome));
		write_call(line, url, "DELETE", NULL, 0U, -1, outcome);
		ol_reply_clear(&outcome->reply);
	}
	outcome_word(outcome);
}

/*
 * Tells which folder a message is in (struct mail_remote's where).
 */
void
mg_where(
	struct mail_line *line,
	const char *stream,
	const char *id,
	char now[MB_STREAM_ROOM],
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	struct mj_value *root;
	const char *parent;
	int error;

	(void)stream;
	now[0] = '\0';
	memset(outcome, 0, sizeof(*outcome));

	error = message_url(line, id, "?$select=id,parentFolderId", url, sizeof(url));
	if (error != 0) {
		outcome->kind = OL_REFUSED;
		outcome_word(outcome);
		return;
	}
	root = NULL;
	mg_get(line, url, 0U, &root, outcome);
	outcome_word(outcome);
	if (outcome->kind != OL_DONE)
		return;

	/* The folder by its stream. */
	parent = ol_json_text(root, "parentFolderId");
	error = EINVAL;
	if (parent != NULL && parent[0] != '\0')
		error = mb_stream(parent, now);
	mj_free(root);
	if (error != 0)
		outcome->kind = OL_BROKEN;
}

/* Writes the address of a message's request; not 0: the id cannot be asked for. */
static int
message_url(
	const struct mail_line *line,
	const char *id,
	const char *tail,
	char *url,
	size_t room)
{
	char encoded[MG_ID_MAX * 3U + 1U];
	int error;

	error = mg_encode(id, encoded, sizeof(encoded));
	if (error != 0)
		return error;
	error = mg_url(line, url, room, "/me/messages/%s%s", encoded, tail);
	return error;
}

/* Writes a JSON object of one member as text. */
static int
object_text(
	const char *key,
	int type,
	const char *text,
	char **body,
	size_t *length)
{
	struct mj_value *root;
	int error;

	/* Makes the object. */
	*body = NULL;
	*length = 0U;
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = mj_set(root, key, type, text);
	if (error == 0)
		error = ol_json_write(root, body, length);
	mj_free(root);
	return error;
}

/*
 * Makes one request that writes.  An answer of success whose body cannot be
 * read, too large or cut, is done all the same: the change was made.
 */
static void
write_call(
	struct mail_line *line,
	const char *url,
	const char *method,
	const char *body,
	size_t length,
	int output,
	struct ol_outcome *outcome)
{
	struct ol_call call;
	int succeeded;

	mg_call_begin(line, &call, url, 0U);
	mg_call_write(&call, method, MG_BODY_JSON, body, length);
	call.request.output = output;
	call.request.output_offset = 0;
	call.request.output_max = WRITE_OUTPUT_MAX;
	if (output < 0)
		call.request.output_max = OL_HTTP_BODY_MAX;
	ol_session_call(line->session, line->http, &call, outcome);

	succeeded = outcome->status >= 200 && outcome->status <= 299;
	if (succeeded != 0 && (outcome->kind == OL_BROKEN || outcome->kind == OL_UNKNOWN))
		outcome->kind = OL_DONE;
}

/* 1: the service does not have the request at all. */
static int
write_refused_method(
	const struct ol_outcome *outcome)
{
	int differs;

	if (outcome->status == 405 || outcome->status == 501)
		return 1;
	if (outcome->status != 400)
		return 0;
	differs = strcasecmp(outcome->word, "BadRequest");
	if (differs != 0)
		return 0;

	/* Succeeded: the code of a request that is not there. */
	return 1;
}

/* A refusal is told by Mail's word, not the service's code. */
static void
outcome_word(
	struct ol_outcome *outcome)
{
	if (outcome->kind == OL_REFUSED || (outcome->status >= 400 && outcome->status <= 499 && outcome->status != 404))
		(void)snprintf(outcome->word, sizeof(outcome->word), "refused");
}

/* The id of the answer when it is another one, malloc'd; NULL when not. */
static char *
moved_id(
	const struct ol_outcome *outcome,
	const char *id)
{
	struct mj_value *root;
	const char *now;
	char *copy;
	int differs;
	int error;

	/* Reads the answer, which may not be one. */
	if (outcome->reply.body == NULL)
		return NULL;
	root = NULL;
	error = ol_json_parse(outcome->reply.body, outcome->reply.length, &root);
	if (error != 0)
		return NULL;

	/* Takes its id when it is new. */
	copy = NULL;
	now = ol_json_text(root, "id");
	if (now != NULL && now[0] != '\0') {
		differs = strcmp(now, id);
		if (differs != 0)
			copy = strdup(now);
	}
	mj_free(root);

	/* Succeeded: a new id, or none. */
	return copy;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What is taken from Microsoft Graph one message at a time, the whole message
 * into a file, and what the service finds when asked to search the mailbox.
 */

#include "userland/desktop/mailsync/graph.h"

#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mailsync/graph-internal.h"
#include "userland/desktop/mailsync/graph-json.h"
#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/mailsync/waiting.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The most results of one search. */
#define MG_FOUND_MAX	50U

static int search_take(const struct mail_line *line, struct mj_value *element, int64_t serial, struct ol_batch *batch);

/*
 * Writes the whole message of an id into a file (struct mail_remote's body).
 *
 * The file output is written from its start and then has the length of the
 * message.  OL_MISSING: the service has it no more.
 */
void
mg_body(
	struct mail_line *line,
	const char *id,
	int output,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char encoded[MG_ID_MAX * 3U + 1U];
	struct ol_call call;
	int status;
	int error;

	memset(outcome, 0, sizeof(*outcome));

	/* An id too long to ask for is refused. */
	error = mg_encode(id, encoded, sizeof(encoded));
	if (error == 0)
		error = mg_url(line, url, sizeof(url), "/me/messages/%s/$value", encoded);
	if (error != 0) {
		outcome->kind = OL_REFUSED;
		return;
	}

	/* The bytes go into the file as they come; a retry writes from the start again. */
	mg_call_begin(line, &call, url, 0U);
	call.request.output = output;
	call.request.output_offset = 0;
	call.request.output_max = MAIL_BODY_MAX;
	ol_session_call(line->session, line->http, &call, outcome);

	/* What an earlier try left behind the message is cut off. */
	if (outcome->kind == OL_DONE) {
		status = ftruncate(output, (off_t)outcome->reply.received);
		if (status != 0)
			outcome->kind = OL_FAILED;
	}
	ol_reply_clear(&outcome->reply);
}

/*
 * Looks for text in the whole mailbox (struct mail_remote's search).
 *
 * Puts at most fifty records under k/found/<serial>/ into the batch, which the
 * caller commits.  more is set when the service has others.  Text with nothing
 * to look for is refused without a request.
 */
void
mg_search(
	struct mail_line *line,
	const char *text,
	int64_t serial,
	struct ol_batch *batch,
	int *more,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char words[OL_HTTP_URL_MAX + 1U];
	const struct mg_state *state;
	struct mj_value *root;
	struct mj_value *value;
	struct mj_value *element;
	char *next;
	char *delta;
	size_t total;
	unsigned taken;
	int status;
	int error;

	*more = 0;
	memset(outcome, 0, sizeof(*outcome));
	state = line->state;

	/* The words go to the service as one quoted text. */
	error = mg_search_words(text, words, sizeof(words));
	if (error == 0)
		error = mg_url(line, url, sizeof(url), "/me/messages?$search=%s&%s&$top=%u", words, MG_SELECT, MG_FOUND_MAX);
	if (error != 0) {
		outcome->kind = OL_REFUSED;
		return;
	}

	root = NULL;
	mg_get(line, url, 0U, &root, outcome);
	if (outcome->kind != OL_DONE)
		return;
	value = ol_json_array(root, "value");
	if (value == NULL) {
		mj_free(root);
		outcome->kind = OL_BROKEN;
		return;
	}

	/* The first fifty that can be read; the others are only counted. */
	total = 0U;
	taken = 0U;
	for (element = value->child; element != NULL; element = element->next) {
		total++;
		if (taken >= MG_FOUND_MAX)
			continue;
		status = search_take(line, element, serial, batch);
		if (status < 0) {
			mj_free(root);
			outcome->kind = OL_FAILED;
			return;
		}
		taken += (unsigned)status;
	}

	/* A next page, followed or not, means there are others. */
	next = NULL;
	delta = NULL;
	error = mg_links(root, state->base, &next, &delta);
	mj_free(root);
	if (total > MG_FOUND_MAX || next != NULL || error == EBADMSG)
		*more = 1;
	free(next);
	free(delta);
	if (error != 0 && error != EBADMSG)
		outcome->kind = OL_FAILED;
}

/* Puts one result's record into the batch.  1: put, 0: passed over, -1: no memory. */
static int
search_take(
	const struct mail_line *line,
	struct mj_value *element,
	int64_t serial,
	struct ol_batch *batch)
{
	char key[MB_KEY_ROOM];
	char found[MB_KEY_ROOM + 32];
	char stream[MB_STREAM_ROOM];
	struct mb_item item;
	const char *id;
	char *folder;
	char *value;
	size_t length;
	int removed;
	int whole;
	int result;
	int error;

	/* Only a message that is there is a result. */
	error = mg_message_id(element, &id, &removed);
	if (error != 0 || removed)
		return 0;

	mb_item_init(&item);
	folder = NULL;
	value = NULL;
	length = 0U;
	result = 0;
	whole = 0;
	error = mg_message_read(element, &item, &whole, &folder);
	if (error == EINVAL)
		goto done;
	if (error != 0)
		goto failed;

	/* Its key comes from the folder it is in; one that cannot be named is passed over. */
	if (folder == NULL)
		goto done;
	if (item.date == 0)
		item.date = mail_line_now(line);
	error = mb_stream(folder, stream);
	if (error == 0)
		error = mb_key(stream, id, key);
	if (error == 0)
		error = mb_found_key(serial, key, found, sizeof(found));
	if (error == EINVAL || error == EMSGSIZE)
		goto done;
	if (error != 0)
		goto failed;

	/* The record is a message's own, without the head of a synced item. */
	error = mb_item_write(&item, &value, &length);
	if (error == EINVAL || error == EMSGSIZE)
		goto done;
	if (error != 0)
		goto failed;
	error = ol_batch_put(batch, found, value, length);
	if (error != 0)
		goto failed;
	result = 1;

done:
	free(value);
	free(folder);
	mb_item_clear(&item);
	return result;

failed:
	free(value);
	free(folder);
	mb_item_clear(&item);
	return -1;
}

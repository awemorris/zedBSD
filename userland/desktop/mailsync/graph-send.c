/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How Microsoft Graph sends a message (send.h's struct mail_sender); the rules
 * are send.c's.
 *
 * Sending is two requests: the first makes a draft of the whole message and
 * delivers nothing, so it may be made again; the second sends that draft.
 * Before a draft is made, the drafts are looked through for one of the same
 * Message-ID, which a cut answer may have left.  A draft that has become a
 * sent message proves arrival.  One that still is a draft proves nothing: a
 * message the service has not sent yet looks the same.
 *
 * A message too large for one request has its draft made without the
 * attachments, which are then added one by one (graph-attach.c).
 */

#include "userland/desktop/mailsync/graph.h"

#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mailer/mail.h"
#include "userland/desktop/mailsync/graph-internal.h"
#include "userland/desktop/mailsync/graph-json.h"
#include "userland/desktop/mailsync/send.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* The largest file of a message taken: the most attachments, encoded, and the words. */
#define SEND_PAYLOAD_MAX	(40 * 1024 * 1024)

/* Room of a Message-ID, of its form in a filter, and of that encoded. */
#define MID_ROOM		1024U
#define MID_QUOTED_ROOM		(MID_ROOM * 2U)
#define MID_ENCODED_ROOM	(MID_QUOTED_ROOM * 3U)

#ifdef MAIL_SEND_TEST_HOOKS
extern void mail_send_test_stop(const char *tag);
#define GRAPH_STOP(tag)		mail_send_test_stop(tag)
#else
#define GRAPH_STOP(tag)		((void)0)
#endif

/*
 * The codes with which Graph surely turns a last request away, and Mail's word
 * for each.  A code not here leaves the result unknown.  Constant.
 */
static const char *const send_refusals[] = {
	"ErrorInvalidRecipients",	"address",
	"ErrorSendAsDenied",		"refused",
	"ErrorAccessDenied",		"refused",
	"ErrorMessageSizeExceeded",	"large",
	NULL
};

static int send_prepare(void *context, struct mail_sending *sending, const struct ol_change *change, const char *payload, struct mail_stage *stage, struct ol_outcome *outcome);
static unsigned send_deliver(void *context, struct mail_sending *sending, const struct ol_change *change, const char *payload, const struct mail_stage *stage, struct ol_outcome *outcome);
static unsigned send_arrived(void *context, const struct ol_change *change, const struct mail_stage *stage, struct ol_outcome *outcome);
static void send_drop_draft(void *context, const struct mail_stage *stage);
static int draft_take(struct mail_line *line, const char *mid, const void *mime, size_t length, int anew, struct mail_stage *stage, int *fresh, struct ol_outcome *outcome);
static void draft_ask(struct mail_line *line, const char *id, int *is_draft, struct ol_outcome *outcome);
static void find_message(struct mail_line *line, const char *folder, const char *mid, char **id, struct ol_outcome *outcome);
static void make_draft(struct mail_line *line, const unsigned char *mime, size_t length, char **id, struct ol_outcome *outcome);
static char *answer_id(const struct ol_outcome *outcome);
static int payload_read(const char *path, unsigned char **bytes, size_t *length);
static const char *change_mid(const struct ol_change *change);
static int quoted(const char *text, char *room, size_t size);
static void prepare_failure(struct ol_outcome *outcome);

/* Graph's sending: the service keeps the copy of a sent message itself. */
const struct mail_sender mg_sender = {
	send_prepare,
	send_deliver,
	send_arrived,
	NULL,			/* copy */
	send_drop_draft,
	0			/* own_outbox */
};

/* Writes the address of a request about one message: tail follows its id. */
int
mg_message_url(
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
	if (error != 0)
		return error;

	/* Succeeded: the address is written. */
	return 0;
}

/*
 * Makes the service hold a draft of the message, with all its attachments,
 * and keeps its id in the stage.  1: the draft of the stage had already been
 * sent.
 */
static int
send_prepare(
	void *context,
	struct mail_sending *sending,
	const struct ol_change *change,
	const char *payload,
	struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	struct mail_line *line = context;
	unsigned char *mime;
	const void *made;
	const char *mid;
	char *rest;
	size_t length;
	size_t made_length;
	size_t rest_length;
	int attachments;
	int anew;
	int fresh;
	int again;
	int sent;
	int error;

	/* The message is found again by its Message-ID. */
	memset(outcome, 0, sizeof(*outcome));
	mid = change_mid(change);
	if (mid == NULL) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "unreadable");
		return 0;
	}

	/* Takes the message; one too large is refused without a request. */
	error = payload_read(payload, &mime, &length);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		if (error == EFBIG) {
			outcome->kind = OL_REFUSED;
			(void)snprintf(outcome->word, sizeof(outcome->word), "large");
		}
		return 0;
	}

	/* One too large for a request gets a draft without its attachments. */
	made = mime;
	made_length = length;
	rest = NULL;
	attachments = length > MG_SEND_MIME_MAX;
	if (attachments != 0) {
		error = mg_attach_rest((const char *)mime, length, &rest, &rest_length, outcome);
		if (error != 0) {
			free(mime);
			return 0;
		}
		made = rest;
		made_length = rest_length;
	}

	/* A draft that does not hold what it should is made anew, once. */
	sent = 0;
	anew = 0;
	for (;;) {
		sent = draft_take(line, mid, made, made_length, anew, stage, &fresh, outcome);
		if (sent != 0 || outcome->kind != OL_DONE)
			break;

		/* The table holds the draft before anything more; a send stays a send. */
		if (stage->stage == MAIL_STAGE_NONE)
			stage->stage = MAIL_STAGE_DRAFT;
		error = mail_stage_store(sending, change, stage);
		if (error != 0) {
			outcome->kind = OL_FAILED;
			break;
		}
		if (attachments == 0)
			break;

		again = mg_attach(line, sending, change, (const char *)mime, length, fresh, stage, outcome);
		if (again == 0)
			break;
		if (anew != 0) {
			outcome->kind = OL_BROKEN;
			break;
		}

		/* What may have arrived is not taken away, only forgotten. */
		if (stage->maybe == 0)
			send_drop_draft(context, stage);
		free(stage->draft);
		stage->draft = NULL;
		stage->attached = 0U;
		anew = 1;
		memset(outcome, 0, sizeof(*outcome));
	}
	free(rest);
	free(mime);

	/* A draft that was sent needs nothing more. */
	if (sent != 0)
		return 1;
	if (outcome->kind != OL_DONE)
		prepare_failure(outcome);
	return 0;
}

/*
 * Takes the draft to send: the stage's, unless it has gone; else, unless one
 * is to be made anew, one of the same Message-ID that a cut answer left; else
 * a new one.  fresh: it was made just now.  1: the stage's had been sent.
 */
static int
draft_take(
	struct mail_line *line,
	const char *mid,
	const void *mime,
	size_t length,
	int anew,
	struct mail_stage *stage,
	int *fresh,
	struct ol_outcome *outcome)
{
	char *id;
	int is_draft;

	/* The draft of an earlier try, unless it has gone or been sent. */
	*fresh = 0;
	if (stage->draft != NULL) {
		draft_ask(line, stage->draft, &is_draft, outcome);
		if (outcome->kind == OL_DONE)
			return is_draft == 0;
		if (outcome->kind != OL_MISSING)
			return 0;
		free(stage->draft);
		stage->draft = NULL;
		memset(outcome, 0, sizeof(*outcome));
	}

	/* A draft a cut answer left is used again; else one is made. */
	stage->attached = 0U;
	id = NULL;
	if (anew == 0) {
		find_message(line, "drafts", mid, &id, outcome);
		if (outcome->kind != OL_DONE) {
			free(id);
			return 0;
		}
	}
	if (id == NULL) {
		memset(outcome, 0, sizeof(*outcome));
		make_draft(line, mime, length, &id, outcome);
		if (outcome->kind != OL_DONE) {
			free(id);
			return 0;
		}
		*fresh = 1;
	}
	stage->draft = id;

	/* Succeeded: the stage names the draft. */
	return 0;
}

/* Sends the draft, after the stage SEND is in the table. */
static unsigned
send_deliver(
	void *context,
	struct mail_sending *sending,
	const struct ol_change *change,
	const char *payload,
	const struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	struct mail_line *line = context;
	char url[OL_HTTP_URL_MAX + 1U];
	struct ol_call call;
	unsigned answer;
	int error;

	(void)change;
	(void)payload;
	memset(outcome, 0, sizeof(*outcome));

	/* The address of the draft's send. */
	error = EINVAL;
	if (stage->draft != NULL)
		error = mg_message_url(line, stage->draft, "/send", url, sizeof(url));
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return MAIL_DELIVER_NOT_ASKED;
	}

	/* Nothing is asked unless the table says it may arrive. */
	error = mail_send_commit(sending);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return MAIL_DELIVER_NOT_ASKED;
	}

	/* The one request that delivers. */
	mg_call_begin(line, &call, url, 0U);
	mg_call_write(&call, "POST", MG_BODY_MIME, NULL, 0U);
	GRAPH_STOP("graph_before_send");
	ol_session_call(line->session, line->http, &call, outcome);
	GRAPH_STOP("graph_after_send");
	answer = mail_deliver_of(outcome, send_refusals);
	ol_reply_clear(&outcome->reply);
	return answer;
}

/*
 * Looks for a proof that the message arrived: its draft has been sent, or a
 * message of its Message-ID is in Sent.
 */
static unsigned
send_arrived(
	void *context,
	const struct ol_change *change,
	const struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	struct mail_line *line = context;
	const char *mid;
	char *id;
	int is_draft;

	memset(outcome, 0, sizeof(*outcome));

	/* The draft tells, while it is there. */
	if (stage->draft != NULL) {
		draft_ask(line, stage->draft, &is_draft, outcome);
		if (outcome->kind == OL_DONE) {
			if (is_draft == 0)
				return MAIL_ARRIVED;
			return MAIL_NO_PROOF;
		}
		if (outcome->kind != OL_MISSING)
			return MAIL_NO_PROOF;
		memset(outcome, 0, sizeof(*outcome));
	}

	/* Else the Sent folder may hold it. */
	mid = change_mid(change);
	if (mid == NULL) {
		outcome->kind = OL_DONE;
		return MAIL_NO_PROOF;
	}
	id = NULL;
	find_message(line, "sentitems", mid, &id, outcome);
	if (id == NULL)
		return MAIL_NO_PROOF;
	free(id);

	/* Succeeded: it is in Sent. */
	return MAIL_ARRIVED;
}

/*
 * Takes away the draft of a message that will not be sent, only after the
 * service says it still is a draft.
 */
static void
send_drop_draft(
	void *context,
	const struct mail_stage *stage)
{
	struct mail_line *line = context;
	char url[OL_HTTP_URL_MAX + 1U];
	struct ol_outcome outcome;
	struct ol_call call;
	int is_draft;
	int error;

	if (stage->draft == NULL)
		return;

	/* Sent, gone or not told: left as it is. */
	memset(&outcome, 0, sizeof(outcome));
	draft_ask(line, stage->draft, &is_draft, &outcome);
	if (outcome.kind != OL_DONE || is_draft == 0) {
		ol_outcome_clear(&outcome);
		return;
	}
	ol_outcome_clear(&outcome);
	error = mg_message_url(line, stage->draft, "", url, sizeof(url));
	if (error != 0)
		return;

	/* A draft that stays is only litter, so the answer does not matter. */
	mg_call_begin(line, &call, url, 0U);
	mg_call_write(&call, "DELETE", MG_BODY_MIME, NULL, 0U);
	memset(&outcome, 0, sizeof(outcome));
	GRAPH_STOP("graph_before_drop");
	ol_session_call(line->session, line->http, &call, &outcome);
	GRAPH_STOP("graph_after_drop");
	ol_outcome_clear(&outcome);
}

/* Asks whether a message is still a draft; OL_MISSING: there is none. */
static void
draft_ask(
	struct mail_line *line,
	const char *id,
	int *is_draft,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	struct mj_value *root;
	int error;

	*is_draft = 0;
	error = mg_message_url(line, id, "?$select=id,isDraft", url, sizeof(url));
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return;
	}
	root = NULL;
	GRAPH_STOP("graph_before_ask");
	mg_get(line, url, 0U, &root, outcome);
	GRAPH_STOP("graph_after_ask");
	if (outcome->kind != OL_DONE)
		return;

	/* An answer that does not say is neither. */
	error = ol_json_boolean(root, "isDraft", is_draft);
	mj_free(root);
	if (error != 0)
		outcome->kind = OL_BROKEN;
}

/*
 * Gives the id of a message of a Message-ID in a folder, malloc'd, or NULL
 * when there is none; OL_DONE either way.
 */
static void
find_message(
	struct mail_line *line,
	const char *folder,
	const char *mid,
	char **id,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char literal[MID_QUOTED_ROOM];
	char encoded[MID_ENCODED_ROOM];
	struct mj_value *root;
	struct mj_value *list;
	const char *found;
	int error;

	/* A quote inside the filter's text is doubled. */
	*id = NULL;
	error = quoted(mid, literal, sizeof(literal));
	if (error == 0)
		error = mg_encode(literal, encoded, sizeof(encoded));
	if (error == 0)
		error = mg_url(line, url, sizeof(url),
			       "/me/mailFolders/%s/messages?$filter=internetMessageId%%20eq%%20%%27%s%%27&$select=id&$top=2",
			       folder, encoded);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	root = NULL;
	GRAPH_STOP("graph_before_find");
	mg_get(line, url, 0U, &root, outcome);
	GRAPH_STOP("graph_after_find");
	if (outcome->kind != OL_DONE)
		return;

	/* The first of them. */
	list = ol_json_array(root, "value");
	if (list == NULL) {
		mj_free(root);
		outcome->kind = OL_BROKEN;
		return;
	}
	if (list->child != NULL) {
		found = ol_json_text(list->child, "id");
		if (found == NULL || found[0] == '\0' || strlen(found) > MG_ID_MAX) {
			outcome->kind = OL_BROKEN;
		} else {
			*id = strdup(found);
			if (*id == NULL)
				outcome->kind = OL_FAILED;
		}
	}
	mj_free(root);
}

/*
 * Makes a draft of the whole message, sent as base64 text.  A success that
 * names no usable id is unknown: the drafts are looked through next time.
 */
static void
make_draft(
	struct mail_line *line,
	const unsigned char *mime,
	size_t length,
	char **id,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	struct ol_call call;
	char *text;
	size_t room;
	size_t encoded;
	int succeeded;
	int error;

	/* The body is the message in base64, without line ends. */
	*id = NULL;
	error = mg_url(line, url, sizeof(url), "/me/messages");
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return;
	}
	room = (length + 2U) / 3U * 4U + 1U;
	text = malloc(room);
	if (text == NULL) {
		outcome->kind = OL_FAILED;
		return;
	}
	encoded = ml_base64_encode(mime, length, text, room);

	/* The answer is the message made, whole. */
	mg_call_begin(line, &call, url, 0U);
	mg_call_write(&call, "POST", MG_BODY_MIME, text, encoded);
	call.request.output_max = OL_HTTP_BODY_MAX;
	GRAPH_STOP("graph_before_create");
	ol_session_call(line->session, line->http, &call, outcome);
	GRAPH_STOP("graph_after_create");
	free(text);

	/* A success whose answer cannot be read is unknown. */
	succeeded = outcome->status >= 200 && outcome->status <= 299;
	if (succeeded != 0 && outcome->kind == OL_BROKEN)
		outcome->kind = OL_UNKNOWN;
	if (outcome->kind == OL_DONE) {
		*id = answer_id(outcome);
		if (*id == NULL)
			outcome->kind = OL_UNKNOWN;
	}
	ol_reply_clear(&outcome->reply);
}

/* The id of an answer's message, malloc'd; NULL when it names none. */
static char *
answer_id(
	const struct ol_outcome *outcome)
{
	struct mj_value *root;
	const char *made;
	char *copy;
	int error;

	if (outcome->reply.body == NULL)
		return NULL;
	root = NULL;
	error = ol_json_parse(outcome->reply.body, outcome->reply.length, &root);
	if (error != 0)
		return NULL;

	/* One usable as an id, or none. */
	copy = NULL;
	made = ol_json_text(root, "id");
	if (made != NULL && made[0] != '\0' && strlen(made) <= MG_ID_MAX)
		copy = strdup(made);
	mj_free(root);

	/* Succeeded: the message's id. */
	return copy;
}

/* Reads the message's file whole; EFBIG when too large for one request. */
static int
payload_read(
	const char *path,
	unsigned char **bytes,
	size_t *length)
{
	struct stat about;
	unsigned char *room;
	size_t at;
	ssize_t got;
	int status;
	int file;

	/* Opens a plain file and looks at its size. */
	*bytes = NULL;
	*length = 0U;
	file = open(path, O_RDONLY | O_CLOEXEC);
	if (file < 0)
		return errno;
	status = fstat(file, &about);
	if (status != 0 || !S_ISREG(about.st_mode)) {
		(void)close(file);
		return EINVAL;
	}
	if (about.st_size > SEND_PAYLOAD_MAX) {
		(void)close(file);
		return EFBIG;
	}

	/* Takes all of it. */
	room = malloc((size_t)about.st_size + 1U);
	if (room == NULL) {
		(void)close(file);
		return ENOMEM;
	}
	at = 0U;
	while (at < (size_t)about.st_size) {
		got = read(file, room + at, (size_t)about.st_size - at);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0) {
			free(room);
			(void)close(file);
			return EIO;
		}
		at += (size_t)got;
	}
	(void)close(file);

	/* Succeeded: the caller owns the bytes. */
	*bytes = room;
	*length = at;
	return 0;
}

/* The Message-ID of a message to send; NULL when the change has none. */
static const char *
change_mid(
	const struct ol_change *change)
{
	const char *mid;

	if (change->patch == NULL || change->patch->type != MJ_OBJECT)
		return NULL;
	mid = ol_json_text(change->patch, "mid");
	if (mid == NULL || mid[0] == '\0' || strlen(mid) >= MID_ROOM)
		return NULL;

	/* Succeeded: the id as the message has it. */
	return mid;
}

/* Copies a text with each quote doubled, as an OData literal holds it. */
static int
quoted(
	const char *text,
	char *room,
	size_t size)
{
	size_t at;
	size_t out;

	out = 0U;
	for (at = 0U; text[at] != '\0'; at++) {
		if (out + 3U > size)
			return EMSGSIZE;
		if (text[at] == '\'') {
			room[out] = '\'';
			out++;
		}
		room[out] = text[at];
		out++;
	}
	room[out] = '\0';

	/* Succeeded: the literal's text. */
	return 0;
}

/*
 * A failure of a request before the last one: a refusal of the message is
 * told by Mail's word; a trouble of the account or the service stays as it is.
 */
static void
prepare_failure(
	struct ol_outcome *outcome)
{
	int large;
	int client;
	int differs;
	int refusal;

	/* Too large by its status or its code. */
	large = 0;
	if (outcome->status == 413)
		large = 1;
	differs = strcmp(outcome->word, "ErrorMessageSizeExceeded");
	if (differs == 0)
		large = 1;

	/* Else only a refusal of this message is told anew. */
	client = outcome->status >= 400 && outcome->status <= 499;
	refusal = outcome->kind == OL_REFUSED || outcome->kind == OL_MISSING || outcome->kind == OL_CONFLICT;
	if (large == 0 && (client == 0 || refusal == 0))
		return;

	outcome->kind = OL_REFUSED;
	(void)snprintf(outcome->word, sizeof(outcome->word), "refused");
	if (large != 0)
		(void)snprintf(outcome->word, sizeof(outcome->word), "large");
}

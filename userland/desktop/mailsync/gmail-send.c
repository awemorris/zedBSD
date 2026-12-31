/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How Gmail sends a message (send.h's struct mail_sender); the rules are
 * send.c's.
 *
 * Sending is two requests: the first uploads the whole message, attachments
 * and all, as a draft and delivers nothing, so it may be made again; the
 * second sends that draft.  Before a draft is made, the drafts are looked
 * through for one of the same Message-ID, which a cut answer may have left,
 * and when a draft had been asked for before, the sent too: the user may
 * have sent that draft elsewhere.  The stage says a draft is being made, with
 * no id yet, before the upload.
 *
 * Gmail takes the draft away when it sends it and puts a new message into the
 * sent.  A draft that is gone proves nothing, as the user can delete one; a
 * message of the Message-ID in the sent proves arrival.  Should the service
 * have given the sent message another Message-ID, the old one stands in its
 * head X-Google-Original-Message-ID, and the conversation of the draft finds
 * it.  The stage's draft holds "<draft's id> <conversation's id>".
 */

#include "userland/desktop/mailsync/gmail.h"

#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mailsync/gmail-internal.h"
#include "userland/desktop/mailsync/gmail-json.h"
#include "userland/desktop/mailsync/send.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* The largest message Gmail takes. */
#define SEND_PAYLOAD_MAX	36700160

/* Room of a Message-ID, of the search for it, and of that encoded. */
#define MID_ROOM		1024U
#define SEARCH_PREFIX		"rfc822msgid:"
#define SEARCH_ROOM		(sizeof(SEARCH_PREFIX) + MID_ROOM)
#define SEARCH_ENCODED_ROOM	(SEARCH_ROOM * 3U)

/* What the stage keeps: the draft's id, a space and the conversation's. */
#define KEPT_ROOM		((GM_ID_MAX + 1U) * 2U)

/* The most bytes of a message's head read for the mail it answers. */
#define HEAD_ROOM		65536U

/* The bytes of one copy into a body, and the most of an answer to it. */
#define COPY_ROOM		65536U
#define ANSWER_MAX		(1024U * 1024U)

/* "zedbsd" and 32 hexadecimal digits: no message holds it by chance. */
#define BOUNDARY_ROOM		40U

/* Room of the head of a body's parts and of its Content-Type. */
#define PART_ROOM		1024U
#define TYPE_ROOM		128U

#ifdef MAIL_SEND_TEST_HOOKS
extern void mail_send_test_stop(const char *tag);
#define GMAIL_STOP(tag)		mail_send_test_stop(tag)
#else
#define GMAIL_STOP(tag)		((void)0)
#endif

/*
 * What a refusal of a message is told by, once refusal_word has named it, and
 * Mail's word for each.  Any other answer leaves the result unknown.
 * Constant.
 */
static const char *const send_refusals[] = {
	"address",	"address",
	"large",	"large",
	NULL
};

static int send_prepare(void *context, struct mail_sending *sending, const struct ol_change *change, const char *payload, struct mail_stage *stage, struct ol_outcome *outcome);
static unsigned send_deliver(void *context, struct mail_sending *sending, const struct ol_change *change, const char *payload, const struct mail_stage *stage, struct ol_outcome *outcome);
static unsigned send_arrived(void *context, const struct ol_change *change, const struct mail_stage *stage, struct ol_outcome *outcome);
static void send_drop_draft(void *context, const struct mail_stage *stage);
static void draft_ask(struct mail_line *line, const char *draft, struct ol_outcome *outcome);
static void draft_find(struct mail_line *line, const char *mid, char *draft, char *thread, struct ol_outcome *outcome);
static void draft_make(struct mail_line *line, const char *directory, const char *payload, char *thread, char *draft, struct ol_outcome *outcome);
static int body_write(const char *directory, const char *payload, const char *thread, const char *boundary, int *file, int64_t *length);
static int payload_copy(const char *payload, int file);
static int bytes_write(int file, const void *bytes, size_t length);
static void sent_find(struct mail_line *line, const char *mid, const char *thread, int *sent, struct ol_outcome *outcome);
static int message_is_sent(struct mj_value *message, const char *mid);
static int header_is(const char *value, const char *mid);
static void reply_thread(struct mail_line *line, const char *payload, char *thread, struct ol_outcome *outcome);
static int reply_to_read(const char *payload, char *mid, size_t room);
static int search_term(const char *mid, char *encoded, size_t room);
static void id_take(struct mj_value *object, const char *key, char *id);
static void stage_split(const char *kept, char *draft, char *thread);
static const char *change_mid(const struct ol_change *change);
static void refusal_word(struct ol_outcome *outcome);
static void prepare_failure(struct ol_outcome *outcome);

/* Gmail's sending: the service keeps the copy of a sent message itself. */
const struct mail_sender gm_sender = {
	send_prepare,
	send_deliver,
	send_arrived,
	NULL,			/* copy */
	send_drop_draft,
	0			/* own_outbox */
};

/*
 * Makes the service hold a draft of the message and keeps its id in the
 * stage.  1: the draft of the stage had already been sent.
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
	char draft[GM_ID_MAX + 1U];
	char thread[GM_ID_MAX + 1U];
	char kept[KEPT_ROOM];
	struct stat about;
	const char *mid;
	char *copy;
	int attempted;
	int sent;
	int status;
	int error;

	/* The message is found again by its Message-ID. */
	memset(outcome, 0, sizeof(*outcome));
	mid = change_mid(change);
	if (mid == NULL) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "unreadable");
		return 0;
	}

	/* One too large is refused without a request. */
	status = stat(payload, &about);
	if (status != 0 || !S_ISREG(about.st_mode)) {
		outcome->kind = OL_FAILED;
		return 0;
	}
	if (about.st_size > SEND_PAYLOAD_MAX) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "large");
		return 0;
	}

	/* A draft stage without an id: an upload was made before, whose answer is lost. */
	attempted = stage->stage == MAIL_STAGE_DRAFT && stage->draft == NULL;

	/* The draft of an earlier try serves, unless it has gone or been sent. */
	stage_split(stage->draft, draft, thread);
	if (draft[0] != '\0') {
		draft_ask(line, draft, outcome);
		if (outcome->kind == OL_DONE)
			return 0;
		if (outcome->kind != OL_MISSING) {
			prepare_failure(outcome);
			return 0;
		}
		sent_find(line, mid, thread, &sent, outcome);
		if (outcome->kind != OL_DONE) {
			prepare_failure(outcome);
			return 0;
		}
		if (sent != 0)
			return 1;
	}
	free(stage->draft);
	stage->draft = NULL;

	/* A draft a cut answer left is used again; else one is made. */
	memset(outcome, 0, sizeof(*outcome));
	draft_find(line, mid, draft, thread, outcome);
	if (outcome->kind != OL_DONE) {
		prepare_failure(outcome);
		return 0;
	}
	if (draft[0] == '\0') {
		/* The draft of an upload made before may have been sent elsewhere. */
		if (attempted != 0) {
			sent_find(line, mid, thread, &sent, outcome);
			if (outcome->kind != OL_DONE) {
				prepare_failure(outcome);
				return 0;
			}
			if (sent != 0)
				return 1;
		}
		reply_thread(line, payload, thread, outcome);
		if (outcome->kind != OL_DONE)
			return 0;

		/* The table holds that an upload is made before it is. */
		if (stage->stage == MAIL_STAGE_NONE) {
			stage->stage = MAIL_STAGE_DRAFT;
			error = mail_stage_store(sending, change, stage);
			if (error != 0) {
				outcome->kind = OL_FAILED;
				return 0;
			}
		}
		draft_make(line, sending->directory, payload, thread, draft, outcome);
		if (outcome->kind != OL_DONE) {
			prepare_failure(outcome);
			return 0;
		}
	}

	/* The table holds the draft before anything more; a send stays a send. */
	(void)snprintf(kept, sizeof(kept), "%s", draft);
	if (thread[0] != '\0')
		(void)snprintf(kept, sizeof(kept), "%s %s", draft, thread);
	copy = strdup(kept);
	if (copy == NULL) {
		outcome->kind = OL_FAILED;
		return 0;
	}
	stage->draft = copy;
	if (stage->stage == MAIL_STAGE_NONE)
		stage->stage = MAIL_STAGE_DRAFT;
	error = mail_stage_store(sending, change, stage);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return 0;
	}

	/* Succeeded: the service holds the draft the stage names. */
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
	char draft[GM_ID_MAX + 1U];
	char thread[GM_ID_MAX + 1U];
	char body[GM_ID_MAX + 16U];
	struct ol_call call;
	unsigned answer;
	int limited;
	int daily;
	int user;
	int length;
	int error;

	(void)change;
	(void)payload;
	memset(outcome, 0, sizeof(*outcome));

	/* The request names the draft. */
	stage_split(stage->draft, draft, thread);
	error = EINVAL;
	if (draft[0] != '\0')
		error = gm_url(line, url, sizeof(url), GM_USER "/drafts/send");
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return MAIL_DELIVER_NOT_ASKED;
	}
	length = snprintf(body, sizeof(body), "{\"id\":\"%s\"}", draft);

	/* Nothing is asked unless the table says it may arrive. */
	error = mail_send_commit(sending);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return MAIL_DELIVER_NOT_ASKED;
	}

	/* The one request that delivers. */
	gm_call_begin(line, &call, url, 0U, GM_COST_SEND);
	gm_call_write(&call, "POST", body, (size_t)length);
	call.request.output_max = ANSWER_MAX;
	GMAIL_STOP("gmail_before_send");
	ol_session_call(line->session, line->http, &call, outcome);
	GMAIL_STOP("gmail_after_send");

	/* Google also says with a 403 that a limit turned the request away unread. */
	limited = strcmp(outcome->word, "rateLimitExceeded");
	user = strcmp(outcome->word, "userRateLimitExceeded");
	daily = strcmp(outcome->word, "dailyLimitExceeded");
	if (outcome->status == 403 && (limited == 0 || user == 0 || daily == 0)) {
		ol_reply_clear(&outcome->reply);
		return MAIL_DELIVER_BEFORE;
	}

	/* Every other answer is sorted by the table of refusals. */
	refusal_word(outcome);
	answer = mail_deliver_of(outcome, send_refusals);
	ol_reply_clear(&outcome->reply);
	return answer;
}

/*
 * Looks for a proof that the message arrived: a message of its Message-ID in
 * the sent.  A draft that is gone is none.
 */
static unsigned
send_arrived(
	void *context,
	const struct ol_change *change,
	const struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	struct mail_line *line = context;
	char draft[GM_ID_MAX + 1U];
	char thread[GM_ID_MAX + 1U];
	const char *mid;
	int sent;

	memset(outcome, 0, sizeof(*outcome));
	outcome->kind = OL_DONE;
	mid = change_mid(change);
	if (mid == NULL)
		return MAIL_NO_PROOF;

	/* The sent may hold it. */
	stage_split(stage->draft, draft, thread);
	sent_find(line, mid, thread, &sent, outcome);
	if (outcome->kind != OL_DONE || sent == 0)
		return MAIL_NO_PROOF;

	/* Succeeded: it is in the sent. */
	return MAIL_ARRIVED;
}

/*
 * Takes away the draft of a message that will not be sent, only after the
 * service says it still holds it.
 */
static void
send_drop_draft(
	void *context,
	const struct mail_stage *stage)
{
	struct mail_line *line = context;
	char url[OL_HTTP_URL_MAX + 1U];
	char draft[GM_ID_MAX + 1U];
	char thread[GM_ID_MAX + 1U];
	struct ol_outcome outcome;
	struct ol_call call;
	int error;

	stage_split(stage->draft, draft, thread);
	if (draft[0] == '\0')
		return;

	/* Gone or not told: left as it is. */
	memset(&outcome, 0, sizeof(outcome));
	draft_ask(line, draft, &outcome);
	if (outcome.kind != OL_DONE) {
		ol_outcome_clear(&outcome);
		return;
	}
	ol_outcome_clear(&outcome);
	error = gm_url(line, url, sizeof(url), GM_USER "/drafts/%s", draft);
	if (error != 0)
		return;

	/* A draft that stays is only litter, so the answer does not matter. */
	gm_call_begin(line, &call, url, 0U, GM_COST_GET);
	gm_call_write(&call, "DELETE", NULL, 0U);
	memset(&outcome, 0, sizeof(outcome));
	GMAIL_STOP("gmail_before_drop");
	ol_session_call(line->session, line->http, &call, &outcome);
	GMAIL_STOP("gmail_after_drop");
	ol_outcome_clear(&outcome);
}

/* Asks whether the service holds a draft; OL_MISSING: it does not. */
static void
draft_ask(
	struct mail_line *line,
	const char *draft,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	struct mj_value *root;
	int error;

	error = gm_url(line, url, sizeof(url), GM_USER "/drafts/%s?format=minimal", draft);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return;
	}
	root = NULL;
	GMAIL_STOP("gmail_before_ask");
	gm_get(line, url, 0U, GM_COST_GET, &root, outcome);
	GMAIL_STOP("gmail_after_ask");
	mj_free(root);
}

/*
 * Gives the id of a draft of a Message-ID and of its conversation, both empty
 * when there is none; OL_DONE either way.
 */
static void
draft_find(
	struct mail_line *line,
	const char *mid,
	char *draft,
	char *thread,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char encoded[SEARCH_ENCODED_ROOM];
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *message;
	int error;

	/* A Message-ID that cannot be searched for finds none. */
	draft[0] = '\0';
	thread[0] = '\0';
	error = search_term(mid, encoded, sizeof(encoded));
	if (error != 0) {
		outcome->kind = OL_DONE;
		return;
	}
	error = gm_url(line, url, sizeof(url), GM_USER "/drafts?maxResults=2&q=%s", encoded);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return;
	}
	root = NULL;
	GMAIL_STOP("gmail_before_find");
	gm_get(line, url, 0U, GM_COST_LIST, &root, outcome);
	GMAIL_STOP("gmail_after_find");
	if (outcome->kind != OL_DONE)
		return;

	/* The first of them; an answer without a list has none. */
	list = ol_json_array(root, "drafts");
	if (list != NULL && list->child != NULL) {
		id_take(list->child, "id", draft);
		message = mj_get(list->child, "message");
		id_take(message, "threadId", thread);
		if (draft[0] == '\0')
			outcome->kind = OL_BROKEN;
	}
	mj_free(root);
}

/*
 * Makes a draft of the whole message, in the conversation thread when it is
 * not empty, and gives its id and the conversation it went into.  A success
 * that names no usable draft is unknown: the drafts are looked through next
 * time.
 */
static void
draft_make(
	struct mail_line *line,
	const char *directory,
	const char *payload,
	char *thread,
	char *draft,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char boundary[BOUNDARY_ROOM];
	char type[TYPE_ROOM];
	char made_thread[GM_ID_MAX + 1U];
	struct ol_header header;
	struct ol_call call;
	struct mj_value *root;
	struct mj_value *message;
	int64_t length;
	int succeeded;
	int file;
	int error;

	/* The body is a file of its own: a message may be large. */
	draft[0] = '\0';
	(void)snprintf(boundary, sizeof(boundary), "zedbsd%08x%08x%08x%08x",
		       (unsigned)arc4random(), (unsigned)arc4random(), (unsigned)arc4random(), (unsigned)arc4random());
	file = -1;
	length = 0;
	error = body_write(directory, payload, thread, boundary, &file, &length);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		if (error == ENOSPC)
			(void)snprintf(outcome->word, sizeof(outcome->word), "disk");
		return;
	}
	error = gm_url(line, url, sizeof(url), "/upload" GM_USER "/drafts?uploadType=multipart");
	if (error != 0) {
		(void)close(file);
		outcome->kind = OL_FAILED;
		return;
	}

	/* A write of parts, not of the JSON alone. */
	(void)snprintf(type, sizeof(type), "multipart/related; boundary=%s", boundary);
	header.name = "Content-Type";
	header.value = type;
	gm_call_begin(line, &call, url, 0U, GM_COST_GET);
	gm_call_write(&call, "POST", NULL, 0U);
	call.request.headers = &header;
	call.request.header_count = 1U;
	call.request.body_file = file;
	call.request.body_offset = 0;
	call.request.body_file_length = length;
	call.request.output_max = ANSWER_MAX;
	GMAIL_STOP("gmail_before_create");
	ol_session_call(line->session, line->http, &call, outcome);
	GMAIL_STOP("gmail_after_create");
	(void)close(file);

	/* A success whose answer cannot be read is unknown. */
	succeeded = outcome->status >= 200 && outcome->status <= 299;
	if (succeeded != 0 && outcome->kind == OL_BROKEN)
		outcome->kind = OL_UNKNOWN;
	if (outcome->kind != OL_DONE) {
		ol_reply_clear(&outcome->reply);
		return;
	}

	/* The draft's id and the conversation of its message. */
	root = NULL;
	error = EINVAL;
	if (outcome->reply.body != NULL)
		error = ol_json_parse(outcome->reply.body, outcome->reply.length, &root);
	ol_reply_clear(&outcome->reply);
	if (error == 0) {
		id_take(root, "id", draft);
		message = mj_get(root, "message");
		id_take(message, "threadId", made_thread);
		if (made_thread[0] != '\0')
			(void)snprintf(thread, GM_ID_MAX + 1U, "%s", made_thread);
		mj_free(root);
	}
	if (draft[0] == '\0')
		outcome->kind = OL_UNKNOWN;
}

/*
 * Writes the body of the upload into a file of the account's directory that
 * has no name from the start: the JSON of the message's conversation, then the
 * message.  The file and its length are the caller's on 0.
 */
static int
body_write(
	const char *directory,
	const char *payload,
	const char *thread,
	const char *boundary,
	int *file,
	int64_t *length)
{
	char path[OL_HTTP_URL_MAX + 1U];
	char head[PART_ROOM];
	char said[GM_ID_MAX + 32U];
	char tail[BOUNDARY_ROOM + 16U];
	off_t at;
	int written;
	int made;
	int error;

	/* A file of its own, which goes when it is closed. */
	written = snprintf(path, sizeof(path), "%s/draft.XXXXXX", directory);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	made = mkstemp(path);
	if (made < 0)
		return errno;
	(void)unlink(path);
	(void)fcntl(made, F_SETFD, FD_CLOEXEC);

	/* The conversation, when the message answers one. */
	(void)snprintf(said, sizeof(said), "{\"message\":{}}");
	if (thread[0] != '\0')
		(void)snprintf(said, sizeof(said), "{\"message\":{\"threadId\":\"%s\"}}", thread);
	written = snprintf(head, sizeof(head),
			   "--%s\r\nContent-Type: application/json; charset=UTF-8\r\n\r\n%s\r\n"
			   "--%s\r\nContent-Type: message/rfc822\r\n\r\n",
			   boundary, said, boundary);
	error = bytes_write(made, head, (size_t)written);

	/* The message, then the end of the parts. */
	if (error == 0)
		error = payload_copy(payload, made);
	written = snprintf(tail, sizeof(tail), "\r\n--%s--\r\n", boundary);
	if (error == 0)
		error = bytes_write(made, tail, (size_t)written);
	at = 0;
	if (error == 0) {
		at = lseek(made, 0, SEEK_CUR);
		if (at < 0)
			error = errno;
	}
	if (error != 0) {
		(void)close(made);
		return error;
	}

	/* Succeeded: the caller owns the file. */
	*file = made;
	*length = (int64_t)at;
	return 0;
}

/* Copies the message's file to the end of a body. */
static int
payload_copy(
	const char *payload,
	int file)
{
	unsigned char *room;
	ssize_t got;
	int source;
	int error;

	source = open(payload, O_RDONLY | O_CLOEXEC);
	if (source < 0)
		return errno;
	room = malloc(COPY_ROOM);
	if (room == NULL) {
		(void)close(source);
		return ENOMEM;
	}

	/* A piece at a time, so that a large message is not held in memory. */
	error = 0;
	for (;;) {
		got = read(source, room, COPY_ROOM);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0)
			error = errno;
		if (got <= 0)
			break;
		error = bytes_write(file, room, (size_t)got);
		if (error != 0)
			break;
	}
	free(room);
	(void)close(source);

	/* Succeeded or not: the error of the copy. */
	return error;
}

/* Writes every byte. */
static int
bytes_write(
	int file,
	const void *bytes,
	size_t length)
{
	const unsigned char *at;
	ssize_t wrote;

	at = bytes;
	while (length > 0U) {
		wrote = write(file, at, length);
		if (wrote < 0 && errno == EINTR)
			continue;
		if (wrote < 0)
			return errno;
		at += wrote;
		length -= (size_t)wrote;
	}

	/* Succeeded: all are written. */
	return 0;
}

/*
 * Looks for the sent message: by its Message-ID, else in its conversation by
 * the Message-ID it had before the service gave it another.  *sent: it is
 * there; OL_DONE when the answer could be told.
 */
static void
sent_find(
	struct mail_line *line,
	const char *mid,
	const char *thread,
	int *sent,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char encoded[SEARCH_ENCODED_ROOM];
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *message;
	int found;
	int error;

	/* The search of the sent. */
	*sent = 0;
	memset(outcome, 0, sizeof(*outcome));
	outcome->kind = OL_DONE;
	error = search_term(mid, encoded, sizeof(encoded));
	if (error == 0) {
		error = gm_url(line, url, sizeof(url), GM_USER "/messages?maxResults=2&labelIds=SENT&q=%s", encoded);
		if (error != 0) {
			outcome->kind = OL_FAILED;
			return;
		}
		root = NULL;
		GMAIL_STOP("gmail_before_search");
		gm_get(line, url, 0U, GM_COST_LIST, &root, outcome);
		GMAIL_STOP("gmail_after_search");
		if (outcome->kind != OL_DONE)
			return;
		list = ol_json_array(root, "messages");
		if (list != NULL && list->child != NULL)
			*sent = 1;
		mj_free(root);
		if (*sent != 0)
			return;
	}

	/* Then the conversation of the draft, when it is known. */
	if (thread[0] == '\0')
		return;
	error = gm_url(line, url, sizeof(url),
		       GM_USER "/threads/%s?format=metadata&metadataHeaders=Message-ID&metadataHeaders=X-Google-Original-Message-ID",
		       thread);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return;
	}
	root = NULL;
	GMAIL_STOP("gmail_before_thread");
	gm_get(line, url, 0U, GM_COST_GET, &root, outcome);
	GMAIL_STOP("gmail_after_thread");
	if (outcome->kind == OL_MISSING) {
		memset(outcome, 0, sizeof(*outcome));
		outcome->kind = OL_DONE;
		return;
	}
	if (outcome->kind != OL_DONE)
		return;
	list = ol_json_array(root, "messages");
	message = NULL;
	if (list != NULL)
		message = list->child;
	while (message != NULL && *sent == 0) {
		found = message_is_sent(message, mid);
		if (found != 0)
			*sent = 1;
		message = message->next;
	}
	mj_free(root);
}

/* Whether a message of a conversation is in the sent and has that Message-ID. */
static int
message_is_sent(
	struct mj_value *message,
	const char *mid)
{
	struct mj_value *labels;
	struct mj_value *headers;
	struct mj_value *payload;
	struct mj_value *element;
	const char *name;
	const char *value;
	int labelled;
	int differs;
	int renamed;
	int same;

	/* Only what is in the sent counts. */
	labels = ol_json_array(message, "labelIds");
	labelled = 0;
	element = NULL;
	if (labels != NULL)
		element = labels->child;
	for (; element != NULL; element = element->next) {
		if (element->type != MJ_STRING)
			continue;
		differs = strcmp(element->text, "SENT");
		if (differs == 0)
			labelled = 1;
	}
	if (labelled == 0)
		return 0;

	/* Its own Message-ID, or the one it was sent with. */
	payload = mj_get(message, "payload");
	headers = ol_json_array(payload, "headers");
	element = NULL;
	if (headers != NULL)
		element = headers->child;
	for (; element != NULL; element = element->next) {
		name = ol_json_text(element, "name");
		value = ol_json_text(element, "value");
		if (name == NULL || value == NULL)
			continue;
		differs = strcasecmp(name, "Message-ID");
		renamed = strcasecmp(name, "X-Google-Original-Message-ID");
		if (differs != 0 && renamed != 0)
			continue;
		same = header_is(value, mid);
		if (same != 0)
			return 1;
	}

	/* Succeeded: it is another message. */
	return 0;
}

/* Whether a header's value is that Message-ID, with space around it or not. */
static int
header_is(
	const char *value,
	const char *mid)
{
	size_t length;
	int differs;

	while (*value == ' ' || *value == '\t')
		value++;
	length = strlen(mid);
	differs = strncmp(value, mid, length);
	if (differs != 0)
		return 0;
	value += length;
	while (*value == ' ' || *value == '\t')
		value++;

	/* Succeeded: only space may follow it. */
	return *value == '\0';
}

/*
 * Gives the conversation of the mail a reply answers, empty when there is
 * none or it cannot be told: the message then goes in a conversation of its
 * own.  Only a cancel or a sign-in that is needed stops the sending here.
 */
static void
reply_thread(
	struct mail_line *line,
	const char *payload,
	char *thread,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char encoded[SEARCH_ENCODED_ROOM];
	char mid[MID_ROOM];
	struct mj_value *root;
	struct mj_value *list;
	int error;

	/* The message it answers is named in its head. */
	thread[0] = '\0';
	memset(outcome, 0, sizeof(*outcome));
	outcome->kind = OL_DONE;
	error = reply_to_read(payload, mid, sizeof(mid));
	if (error == 0)
		error = search_term(mid, encoded, sizeof(encoded));
	if (error == 0)
		error = gm_url(line, url, sizeof(url), GM_USER "/messages?maxResults=1&q=%s", encoded);
	if (error != 0)
		return;

	root = NULL;
	GMAIL_STOP("gmail_before_reply");
	gm_get(line, url, 0U, GM_COST_LIST, &root, outcome);
	GMAIL_STOP("gmail_after_reply");
	if (outcome->kind == OL_CANCELLED || outcome->kind == OL_SIGN_IN)
		return;
	if (outcome->kind == OL_DONE) {
		list = ol_json_array(root, "messages");
		if (list != NULL && list->child != NULL)
			id_take(list->child, "threadId", thread);
		mj_free(root);
	}

	/* A search that failed otherwise leaves the reply without one. */
	memset(outcome, 0, sizeof(*outcome));
	outcome->kind = OL_DONE;
}

/*
 * Reads the Message-ID of In-Reply-To from a message's head; not 0: there is
 * none that can be read.
 */
static int
reply_to_read(
	const char *payload,
	char *mid,
	size_t room)
{
	static const char name[] = "In-Reply-To:";
	char *head;
	const char *line;
	const char *start;
	const char *end;
	const char *next;
	ssize_t got;
	size_t length;
	size_t at;
	int differs;
	int source;
	int error;

	/* The head is at the start of the file. */
	source = open(payload, O_RDONLY | O_CLOEXEC);
	if (source < 0)
		return errno;
	head = malloc(HEAD_ROOM + 1U);
	if (head == NULL) {
		(void)close(source);
		return ENOMEM;
	}
	length = 0U;
	while (length < HEAD_ROOM) {
		got = read(source, head + length, HEAD_ROOM - length);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			break;
		length += (size_t)got;
	}
	head[length] = '\0';
	(void)close(source);

	/* The field's line and those that continue it, up to the head's end. */
	error = ENOENT;
	line = head;
	while (*line != '\0' && *line != '\r' && *line != '\n') {
		differs = strncasecmp(line, name, sizeof(name) - 1U);
		next = strchr(line, '\n');
		while (next != NULL && (next[1] == ' ' || next[1] == '\t'))
			next = strchr(next + 1, '\n');
		if (next == NULL)
			next = line + strlen(line);
		if (differs != 0) {
			line = next;
			if (*line == '\n')
				line++;
			continue;
		}

		/* The first address in angle brackets is the message answered. */
		start = strchr(line, '<');
		end = NULL;
		if (start != NULL && start < next)
			end = strchr(start, '>');
		if (end != NULL && end < next) {
			at = (size_t)(end - start) + 1U;
			if (at < room) {
				memcpy(mid, start, at);
				mid[at] = '\0';
				error = 0;
			}
		}
		break;
	}
	free(head);

	/* Succeeded or not: whether mid holds it. */
	return error;
}

/*
 * Writes the search for a Message-ID, encoded for a URL; EINVAL: one that a
 * search cannot hold.
 */
static int
search_term(
	const char *mid,
	char *encoded,
	size_t room)
{
	char term[SEARCH_ROOM];
	unsigned char byte;
	size_t length;
	size_t at;
	int error;

	/* Without the angle brackets around it. */
	length = strlen(mid);
	if (length >= 2U && mid[0] == '<' && mid[length - 1U] == '>') {
		mid++;
		length -= 2U;
	}
	if (length == 0U || length >= MID_ROOM)
		return EINVAL;

	/* Space, a quote or a control would end or change the search. */
	for (at = 0U; at < length; at++) {
		byte = (unsigned char)mid[at];
		if (byte <= ' ' || byte == 0x7fU || byte == '"')
			return EINVAL;
	}
	(void)snprintf(term, sizeof(term), SEARCH_PREFIX "%.*s", (int)length, mid);
	error = gm_encode(term, encoded, room);
	if (error != 0)
		return error;

	/* Succeeded: the text of q. */
	return 0;
}

/* Copies an id of a JSON object; empty when there is none usable. */
static void
id_take(
	struct mj_value *object,
	const char *key,
	char *id)
{
	const char *text;
	int good;

	id[0] = '\0';
	text = ol_json_text(object, key);
	good = gm_id_good(text);
	if (good != 0)
		(void)snprintf(id, GM_ID_MAX + 1U, "%s", text);
}

/* Splits what the stage keeps into the draft's id and the conversation's. */
static void
stage_split(
	const char *kept,
	char *draft,
	char *thread)
{
	const char *space;
	size_t length;
	int good;

	draft[0] = '\0';
	thread[0] = '\0';
	if (kept == NULL)
		return;
	space = strchr(kept, ' ');
	length = strlen(kept);
	if (space != NULL)
		length = (size_t)(space - kept);
	if (length == 0U || length > GM_ID_MAX)
		return;
	memcpy(draft, kept, length);
	draft[length] = '\0';
	good = gm_id_good(draft);
	if (good == 0) {
		draft[0] = '\0';
		return;
	}

	/* The conversation is there when it was told. */
	if (space == NULL)
		return;
	good = gm_id_good(space + 1);
	if (good != 0)
		(void)snprintf(thread, GM_ID_MAX + 1U, "%s", space + 1);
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

/*
 * Names a refusal that is sure with the word of the table: one too large, or
 * a receiver Google cannot take.  Any other answer keeps the service's word.
 */
static void
refusal_word(
	struct ol_outcome *outcome)
{
	/* The starts of the messages Google refuses a receiver with. */
	static const char *const receivers[] = {
		"Invalid To header",
		"Invalid Cc header",
		"Invalid Bcc header",
		"Recipient address required"
	};
	size_t at;
	int differs;
	int upload;
	int argument;

	upload = strcmp(outcome->word, "uploadTooLarge");
	if (outcome->status == 413 || upload == 0) {
		(void)snprintf(outcome->word, sizeof(outcome->word), "large");
		return;
	}
	argument = strcmp(outcome->word, "invalidArgument");
	if (outcome->status != 400 || argument != 0)
		return;
	for (at = 0U; at < sizeof(receivers) / sizeof(receivers[0]); at++) {
		differs = strncmp(outcome->text, receivers[at], strlen(receivers[at]));
		if (differs == 0) {
			(void)snprintf(outcome->word, sizeof(outcome->word), "address");
			return;
		}
	}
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
	int address;
	int client;
	int refusal;
	int differs;

	refusal_word(outcome);
	differs = strcmp(outcome->word, "large");
	large = differs == 0;
	differs = strcmp(outcome->word, "address");
	address = differs == 0;

	/* Only a refusal of this message is told anew. */
	client = outcome->status >= 400 && outcome->status <= 499;
	refusal = outcome->kind == OL_REFUSED || outcome->kind == OL_MISSING || outcome->kind == OL_CONFLICT;
	if (large == 0 && (client == 0 || refusal == 0))
		return;

	outcome->kind = OL_REFUSED;
	if (large == 0 && address == 0)
		(void)snprintf(outcome->word, sizeof(outcome->word), "refused");
}

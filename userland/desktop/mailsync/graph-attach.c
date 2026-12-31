/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The attachments of a message too large for one request to Microsoft Graph.
 * Its draft is made of the message without them (graph-send.c), and each is
 * added to it: a small one in one request, a larger one in pieces to an
 * address the service gives.  That address is as good as a credential and is
 * kept nowhere.
 *
 * A request whose answer was cut may have added its attachment, so before
 * adding more to a draft that was there before, the service is asked what it
 * has, and a draft that does not hold what it should is made again.
 */

#include "userland/desktop/mailsync/graph.h"

#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/tls.h"
#include "userland/desktop/mailer/mail.h"
#include "userland/desktop/mailer/parts.h"
#include "userland/desktop/mailsync/graph-internal.h"
#include "userland/desktop/mailsync/graph-json.h"
#include "userland/desktop/mailsync/send.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* The most bytes of all the attachments of one message, decoded. */
#define ATTACH_SUM_MAX		26214400

/* A smaller attachment goes in one request; the others in pieces of this size. */
#define ATTACH_SMALL_MAX	3000000
#define ATTACH_PIECE		3932160

/* The tries again of one upload in one call, after a piece that failed. */
#define ATTACH_AGAIN_MAX	2U

/* The most pages of the service's list of a draft's attachments. */
#define ATTACH_PAGES_MAX	8U

/* Room of the path of the file an attachment is decoded into. */
#define ATTACH_PATH_ROOM	4096U

#ifdef MAIL_SEND_TEST_HOOKS
extern void mail_send_test_stop(const char *tag);
#define ATTACH_STOP(tag)	mail_send_test_stop(tag)
#else
#define ATTACH_STOP(tag)	((void)0)
#endif

/* The attachments of a message, in the order they are added. */
struct attach_set {
	struct ml_part *parts;		/* every leaf; owned */
	size_t files[ML_PARTS_MAX];	/* the leaves that are attachments */
	size_t count;
};

/* One attachment the service lists. */
struct attach_listed {
	char *name;
	int64_t size;
	int taken;	/* matched with one of the message's */
};

/* The service's list of a draft's attachments. */
struct attach_list {
	struct attach_listed *items;	/* owned, with their names */
	size_t count;
	size_t room;
};

static int set_read(const char *raw, size_t length, struct attach_set *set);
static void set_clear(struct attach_set *set);
static void list_read(struct mail_line *line, const char *draft, struct attach_list *list, struct ol_outcome *outcome);
static int list_add(struct attach_list *list, struct mj_value *page);
static void list_clear(struct attach_list *list);
static int list_holds(struct attach_list *list, const struct attach_set *set, size_t wanted);
static void attach_one(struct mail_line *line, const char *draft, const char *raw, const struct ml_part *part, int *upload, struct ol_outcome *outcome);
static int part_decode(struct mail_line *line, const char *raw, const struct ml_part *part, char path[ATTACH_PATH_ROOM], int64_t *size);
static void attach_small(struct mail_line *line, const char *draft, const struct ml_part *part, int file, size_t size, struct ol_outcome *outcome);
static void attach_pieces(struct mail_line *line, const char *draft, const struct ml_part *part, int file, int64_t size, struct ol_outcome *outcome);
static void session_make(struct mail_line *line, const char *draft, const struct ml_part *part, int64_t size, char **address, struct ol_outcome *outcome);
static int address_allowed(const struct mail_line *line, const char *address);
static int again_after(const struct ol_outcome *outcome);

/*
 * Gives the message without its attachments, of which the draft is made;
 * the caller frees it.  A message that cannot go this way is refused with no
 * request: not 0, and the outcome says why.
 */
int
mg_attach_rest(
	const char *raw,
	size_t length,
	char **rest,
	size_t *rest_length,
	struct ol_outcome *outcome)
{
	struct attach_set set;
	int64_t sum;
	size_t at;
	int large;
	int error;

	*rest = NULL;
	*rest_length = 0U;

	/* Only attachments can be left out of the draft. */
	error = set_read(raw, length, &set);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return error;
	}
	sum = 0;
	for (at = 0U; at < set.count; at++)
		sum += set.parts[set.files[at]].size;
	large = set.count == 0U || sum > ATTACH_SUM_MAX;
	set_clear(&set);

	/* The rest must fit in one request. */
	if (large == 0) {
		error = ml_parts_without_files(raw, length, rest, rest_length);
		if (error != 0) {
			outcome->kind = OL_FAILED;
			return error;
		}
		if (*rest_length > MG_SEND_MIME_MAX) {
			free(*rest);
			*rest = NULL;
			*rest_length = 0U;
			large = 1;
		}
	}
	if (large != 0) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "large");
		return EFBIG;
	}

	/* Succeeded: the draft can be made of the rest. */
	return 0;
}

/*
 * Adds to the draft of the stage the attachments it does not have yet, and
 * counts each in the table.  fresh: the draft was made just now and has none.
 *
 * 1: the draft does not hold what it should and must be made again.  Else 0,
 * with OL_DONE when every attachment is in.
 */
int
mg_attach(
	struct mail_line *line,
	struct mail_sending *sending,
	const struct ol_change *change,
	const char *raw,
	size_t length,
	int fresh,
	struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	struct attach_set set;
	struct attach_list list;
	unsigned again;
	int cancelled;
	int upload;
	int retried;
	int holds;
	int look;
	int error;

	error = set_read(raw, length, &set);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return 0;
	}
	memset(&list, 0, sizeof(list));
	again = 0U;
	look = fresh == 0;

	/* One attachment a turn, looking first where an answer may have been lost. */
	for (;;) {
		if (look != 0) {
			list_read(line, stage->draft, &list, outcome);
			if (outcome->kind != OL_DONE)
				break;

			/* What was counted, or that and the next one, which had arrived. */
			holds = stage->attached <= set.count && list.count == stage->attached;
			if (holds != 0)
				holds = list_holds(&list, &set, stage->attached);
			if (holds == 0 && stage->attached < set.count && list.count == (size_t)stage->attached + 1U) {
				holds = list_holds(&list, &set, (size_t)stage->attached + 1U);
				if (holds != 0) {
					stage->attached++;
					error = mail_stage_store(sending, change, stage);
					if (error != 0) {
						outcome->kind = OL_FAILED;
						break;
					}
				}
			}
			if (holds == 0) {
				list_clear(&list);
				set_clear(&set);
				return 1;
			}
			look = 0;
		}
		if (stage->attached >= set.count) {
			outcome->kind = OL_DONE;
			break;
		}

		/* A thread told to stop adds no more. */
		cancelled = 0;
		if (line->cancel != NULL)
			cancelled = ol_cancel_is_set(line->cancel);
		if (cancelled != 0) {
			outcome->kind = OL_CANCELLED;
			break;
		}

		memset(outcome, 0, sizeof(*outcome));
		attach_one(line, stage->draft, raw, &set.parts[set.files[stage->attached]], &upload, outcome);
		if (outcome->kind == OL_DONE) {
			stage->attached++;
			ATTACH_STOP("graph_before_count");
			error = mail_stage_store(sending, change, stage);
			ATTACH_STOP("graph_after_count");
			if (error != 0) {
				outcome->kind = OL_FAILED;
				break;
			}
			continue;
		}

		/* A piece that failed: the upload starts over, after a look. */
		retried = 0;
		if (upload != 0)
			retried = again_after(outcome);
		if (retried == 0)
			break;
		if (again >= ATTACH_AGAIN_MAX) {
			outcome->kind = OL_UNKNOWN;
			break;
		}
		again++;
		look = 1;
		memset(outcome, 0, sizeof(*outcome));
	}

	list_clear(&list);
	set_clear(&set);

	/* Succeeded: the outcome says how far it came. */
	return 0;
}

/* Reads the leaves of a message and picks its attachments. */
static int
set_read(
	const char *raw,
	size_t length,
	struct attach_set *set)
{
	size_t count;
	size_t at;
	int error;

	memset(set, 0, sizeof(*set));
	set->parts = malloc(ML_PARTS_MAX * sizeof(*set->parts));
	if (set->parts == NULL)
		return ENOMEM;
	count = 0U;
	error = ml_parts_read(raw, length, set->parts, ML_PARTS_MAX, &count);
	if (error != 0) {
		set_clear(set);
		return error;
	}
	for (at = 0U; at < count; at++) {
		if (set->parts[at].file == 0)
			continue;
		set->files[set->count] = at;
		set->count++;
	}

	/* Succeeded: the attachments in the message's order. */
	return 0;
}

/* Releases what a set owns. */
static void
set_clear(
	struct attach_set *set)
{
	free(set->parts);
	set->parts = NULL;
	set->count = 0U;
}

/*
 * Reads what the service says the draft has.  Pictures inside the words come
 * with the draft and are not counted.
 */
static void
list_read(
	struct mail_line *line,
	const char *draft,
	struct attach_list *list,
	struct ol_outcome *outcome)
{
	const struct mg_state *state;
	char url[OL_HTTP_URL_MAX + 1U];
	struct mj_value *root;
	char *next;
	char *delta;
	size_t length;
	unsigned pages;
	int error;

	state = line->state;
	list_clear(list);
	memset(outcome, 0, sizeof(*outcome));
	error = mg_message_url(line, draft, "/attachments?$select=id,name,size,isInline&$top=50", url, sizeof(url));
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	/* Each page, while the service names a next one. */
	for (pages = 0U; pages < ATTACH_PAGES_MAX; pages++) {
		root = NULL;
		memset(outcome, 0, sizeof(*outcome));
		ATTACH_STOP("graph_before_list");
		mg_get(line, url, 0U, &root, outcome);
		ATTACH_STOP("graph_after_list");
		if (outcome->kind != OL_DONE)
			return;
		error = list_add(list, root);
		if (error != 0) {
			mj_free(root);
			outcome->kind = OL_BROKEN;
			if (error == ENOMEM)
				outcome->kind = OL_FAILED;
			return;
		}

		/* The next page, only when it is at the service: the request carries the sign-in. */
		error = mg_links(root, state->base, &next, &delta);
		mj_free(root);
		if (error != 0) {
			outcome->kind = OL_BROKEN;
			if (error == ENOMEM)
				outcome->kind = OL_FAILED;
			return;
		}
		free(delta);
		if (next == NULL)
			return;
		length = strlen(next);
		if (length >= sizeof(url)) {
			free(next);
			outcome->kind = OL_BROKEN;
			return;
		}
		memcpy(url, next, length + 1U);
		free(next);
	}

	/* A list without an end. */
	outcome->kind = OL_BROKEN;
}

/* Adds one page of the list. */
static int
list_add(
	struct attach_list *list,
	struct mj_value *page)
{
	struct attach_listed *grown;
	struct mj_value *values;
	struct mj_value *element;
	const char *name;
	int64_t size;
	size_t room;
	int inside;
	int error;

	values = ol_json_array(page, "value");
	if (values == NULL)
		return EINVAL;
	for (element = values->child; element != NULL; element = element->next) {
		inside = 0;
		error = ol_json_boolean(element, "isInline", &inside);
		if (error == 0 && inside != 0)
			continue;
		name = ol_json_text(element, "name");
		size = 0;
		error = ol_json_integer(element, "size", &size);
		if (name == NULL || error != 0)
			return EINVAL;
		if (list->count == list->room) {
			room = list->room * 2U + 8U;
			grown = realloc(list->items, room * sizeof(*grown));
			if (grown == NULL)
				return ENOMEM;
			list->items = grown;
			list->room = room;
		}
		list->items[list->count].name = strdup(name);
		if (list->items[list->count].name == NULL)
			return ENOMEM;
		list->items[list->count].size = size;
		list->items[list->count].taken = 0;
		list->count++;
	}

	/* Succeeded: the page is in the list. */
	return 0;
}

/* Releases what a list owns and leaves it empty. */
static void
list_clear(
	struct attach_list *list)
{
	size_t at;

	for (at = 0U; at < list->count; at++)
		free(list->items[at].name);
	free(list->items);
	memset(list, 0, sizeof(*list));
}

/*
 * Whether the list is the message's first wanted attachments, in any order:
 * each one a listed item of its name that is at least its size (the service
 * counts more than the bytes).
 */
static int
list_holds(
	struct attach_list *list,
	const struct attach_set *set,
	size_t wanted)
{
	const struct ml_part *part;
	int done[ML_PARTS_MAX];
	size_t largest;
	size_t turn;
	size_t at;
	int differs;
	int found;

	for (at = 0U; at < list->count; at++)
		list->items[at].taken = 0;
	memset(done, 0, sizeof(done));

	/* The largest first, so that no smaller one takes the only item it fits. */
	for (turn = 0U; turn < wanted; turn++) {
		largest = wanted;
		for (at = 0U; at < wanted; at++) {
			if (done[at] != 0)
				continue;
			if (largest == wanted || set->parts[set->files[at]].size > set->parts[set->files[largest]].size)
				largest = at;
		}
		done[largest] = 1;
		part = &set->parts[set->files[largest]];
		found = 0;
		for (at = 0U; at < list->count && found == 0; at++) {
			if (list->items[at].taken != 0 || list->items[at].size < part->size)
				continue;
			differs = strcmp(list->items[at].name, part->name);
			if (differs != 0)
				continue;
			list->items[at].taken = 1;
			found = 1;
		}
		if (found == 0)
			return 0;
	}

	/* Succeeded: every one of them is there. */
	return 1;
}

/* Adds one attachment to the draft.  upload: it went in pieces. */
static void
attach_one(
	struct mail_line *line,
	const char *draft,
	const char *raw,
	const struct ml_part *part,
	int *upload,
	struct ol_outcome *outcome)
{
	char path[ATTACH_PATH_ROOM];
	int64_t size;
	int file;
	int error;

	/* The attachment's own bytes, in a file of the account. */
	*upload = 0;
	size = 0;
	error = part_decode(line, raw, part, path, &size);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return;
	}
	file = open(path, O_RDONLY | O_CLOEXEC);
	if (file < 0) {
		(void)unlink(path);
		outcome->kind = OL_FAILED;
		return;
	}

	if (size < ATTACH_SMALL_MAX) {
		attach_small(line, draft, part, file, (size_t)size, outcome);
	} else {
		*upload = 1;
		attach_pieces(line, draft, part, file, size, outcome);
	}

	(void)close(file);
	(void)unlink(path);
}

/* Decodes an attachment into the account's one file for it. */
static int
part_decode(
	struct mail_line *line,
	const char *raw,
	const struct ml_part *part,
	char path[ATTACH_PATH_ROOM],
	int64_t *size)
{
	struct stat about;
	int length;
	int file;
	int status;
	int error;

	length = snprintf(path, ATTACH_PATH_ROOM, "%s/upload.new", line->directory);
	if (length < 0 || (size_t)length >= ATTACH_PATH_ROOM)
		return ENAMETOOLONG;
	file = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (file < 0)
		return errno;
	error = ml_part_write(raw, part, file);
	status = fstat(file, &about);
	if (error == 0 && status != 0)
		error = errno;
	status = close(file);
	if (error == 0 && status != 0)
		error = errno;
	if (error != 0) {
		(void)unlink(path);
		return error;
	}

	/* Succeeded: the file holds the attachment. */
	*size = (int64_t)about.st_size;
	return 0;
}

/* Adds a small attachment with one request that carries its bytes. */
static void
attach_small(
	struct mail_line *line,
	const char *draft,
	const struct ml_part *part,
	int file,
	size_t size,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	struct ol_call call;
	struct mj_value *root;
	unsigned char *bytes;
	char *text;
	char *body;
	size_t body_length;
	size_t room;
	size_t at;
	ssize_t got;
	int null_file;
	int error;

	/* The bytes, then their base64. */
	bytes = malloc(size + 1U);
	room = (size + 2U) / 3U * 4U + 1U;
	text = malloc(room);
	root = mj_new(MJ_OBJECT);
	body = NULL;
	null_file = -1;
	error = 0;
	if (bytes == NULL || text == NULL || root == NULL)
		error = ENOMEM;
	at = 0U;
	while (error == 0 && at < size) {
		got = read(file, bytes + at, size - at);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			error = EIO;
		else
			at += (size_t)got;
	}
	if (error == 0) {
		(void)ml_base64_encode(bytes, size, text, room);
		error = ol_json_set_text(root, "@odata.type", "#microsoft.graph.fileAttachment");
	}
	if (error == 0)
		error = ol_json_set_text(root, "name", part->name);
	if (error == 0)
		error = ol_json_set_text(root, "contentType", part->type);
	if (error == 0)
		error = ol_json_set_text(root, "contentBytes", text);
	if (error == 0)
		error = ol_json_write(root, &body, &body_length);
	free(bytes);
	free(text);
	mj_free(root);
	if (error == 0)
		error = mg_message_url(line, draft, "/attachments", url, sizeof(url));

	/* The answer repeats the attachment and is not needed. */
	if (error == 0) {
		null_file = open("/dev/null", O_WRONLY | O_CLOEXEC);
		if (null_file < 0)
			error = errno;
	}
	if (error != 0) {
		free(body);
		outcome->kind = OL_FAILED;
		return;
	}
	mg_call_begin(line, &call, url, 0U);
	mg_call_write(&call, "POST", MG_BODY_JSON, body, body_length);
	call.request.output = null_file;
	call.request.output_max = MG_DISCARD_MAX;
	ATTACH_STOP("graph_before_attach");
	ol_session_call(line->session, line->http, &call, outcome);
	ATTACH_STOP("graph_after_attach");
	ol_reply_clear(&outcome->reply);
	(void)close(null_file);
	free(body);
}

/* Adds a large attachment: a session of the service, then its bytes in pieces. */
static void
attach_pieces(
	struct mail_line *line,
	const char *draft,
	const struct ml_part *part,
	int file,
	int64_t size,
	struct ol_outcome *outcome)
{
	struct ol_header headers[1];
	struct ol_call call;
	char range[96];
	char *address;
	int64_t next;
	int64_t length;
	int last;

	address = NULL;
	session_make(line, draft, part, size, &address, outcome);
	if (outcome->kind != OL_DONE)
		return;

	/* Each piece in turn; the last one makes the attachment (201). */
	for (next = 0; next < size; next += length) {
		length = size - next;
		if (length > ATTACH_PIECE)
			length = ATTACH_PIECE;
		last = next + length == size;
		(void)snprintf(range, sizeof(range), "bytes %lld-%lld/%lld",
			       (long long)next, (long long)(next + length - 1), (long long)size);
		headers[0].name = "Content-Range";
		headers[0].value = range;

		/* No credential goes to the upload's own address. */
		memset(&call, 0, sizeof(call));
		ol_request_init(&call.request);
		call.request.method = "PUT";
		call.request.url = address;
		call.request.headers = headers;
		call.request.header_count = 1U;
		call.request.body_file = file;
		call.request.body_offset = next;
		call.request.body_file_length = length;
		call.request.cancel = line->cancel;
		call.flags = OL_CALL_PLAIN | OL_CALL_WRITE;
		call.cost = 1U;
		memset(outcome, 0, sizeof(*outcome));
		ATTACH_STOP("graph_before_piece");
		ol_session_call(line->session, line->http, &call, outcome);
		ATTACH_STOP("graph_after_piece");
		ol_reply_clear(&outcome->reply);
		if (outcome->kind != OL_DONE)
			break;
		if ((last != 0 && outcome->status != 201) || (last == 0 && outcome->status != 200)) {
			outcome->kind = OL_BROKEN;
			break;
		}
	}

	free(address);
}

/* Asks the service for the address the attachment's bytes go to. */
static void
session_make(
	struct mail_line *line,
	const char *draft,
	const struct ml_part *part,
	int64_t size,
	char **address,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	struct ol_call call;
	struct mj_value *root;
	struct mj_value *item;
	struct mj_value *answer;
	const char *given;
	char *body;
	size_t body_length;
	int allowed;
	int error;

	*address = NULL;

	/* What is to come: its name, size and type. */
	body = NULL;
	root = mj_new(MJ_OBJECT);
	item = NULL;
	error = 0;
	if (root == NULL)
		error = ENOMEM;
	if (error == 0)
		error = mj_set(root, "AttachmentItem", MJ_OBJECT, "");
	if (error == 0)
		item = mj_get(root, "AttachmentItem");
	if (error == 0)
		error = ol_json_set_text(item, "attachmentType", "file");
	if (error == 0)
		error = ol_json_set_text(item, "name", part->name);
	if (error == 0)
		error = ol_json_set_integer(item, "size", size);
	if (error == 0)
		error = ol_json_set_text(item, "contentType", part->type);
	if (error == 0)
		error = ol_json_write(root, &body, &body_length);
	mj_free(root);
	if (error == 0)
		error = mg_message_url(line, draft, "/attachments/createUploadSession", url, sizeof(url));
	if (error != 0) {
		free(body);
		outcome->kind = OL_FAILED;
		return;
	}

	mg_call_begin(line, &call, url, 0U);
	mg_call_write(&call, "POST", MG_BODY_JSON, body, body_length);
	ATTACH_STOP("graph_before_session");
	ol_session_call(line->session, line->http, &call, outcome);
	ATTACH_STOP("graph_after_session");
	free(body);
	if (outcome->kind != OL_DONE) {
		ol_reply_clear(&outcome->reply);
		return;
	}

	/* The address must be one of the service's. */
	answer = NULL;
	given = NULL;
	if (outcome->reply.body != NULL) {
		error = ol_json_parse(outcome->reply.body, outcome->reply.length, &answer);
		if (error == 0)
			given = ol_json_text(answer, "uploadUrl");
	}
	allowed = 0;
	if (given != NULL)
		allowed = address_allowed(line, given);
	if (allowed != 0) {
		*address = strdup(given);
		if (*address == NULL)
			outcome->kind = OL_FAILED;
	} else {
		outcome->kind = OL_BROKEN;
	}
	mj_free(answer);
	ol_reply_clear(&outcome->reply);
}

/* Whether an upload's address is an https one of Outlook or of the service's own host. */
static int
address_allowed(
	const struct mail_line *line,
	const char *address)
{
	const struct mg_state *state;
	const char *hosts[4];
	const char *host;
	const char *slash;
	char own[256];
	size_t length;
	int differs;
	int allowed;

	length = strlen(address);
	differs = strncmp(address, "https://", 8U);
	if (differs != 0 || length > OL_HTTP_URL_MAX)
		return 0;

	/* The host of the service's address, its port with it. */
	state = line->state;
	own[0] = '\0';
	differs = strncmp(state->base, "https://", 8U);
	if (differs == 0) {
		host = state->base + 8;
		slash = strchr(host, '/');
		length = strlen(host);
		if (slash != NULL)
			length = (size_t)(slash - host);
		if (length < sizeof(own)) {
			memcpy(own, host, length);
			own[length] = '\0';
		}
	}

	hosts[0] = "outlook.office.com";
	hosts[1] = "outlook.office365.com";
	hosts[2] = ".outlook.com";
	hosts[3] = own;
	allowed = ol_http_host_allowed(address, hosts, 4U);

	/* Succeeded: whether bytes may go there. */
	return allowed;
}

/*
 * Whether an upload that failed so is started over: a cut, a server's
 * failure, or a session that has gone.  A wait or a sign-in is not.
 */
static int
again_after(
	const struct ol_outcome *outcome)
{
	switch (outcome->kind) {
	case OL_UNKNOWN:
	case OL_OFFLINE:
	case OL_SERVER:
	case OL_MISSING:
		return 1;
	default:
		break;
	}

	/* Succeeded: it is told as it is. */
	return 0;
}

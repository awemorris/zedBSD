/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Mail kept by Gmail, behind struct mail_remote (remote.h): how the adapter
 * is opened, how a request is made, and the list of folders.
 *
 * Gmail has no folders: a message has labels.  Each label of the user's and
 * the service's own places are folders here, and one more, the archive, holds
 * what is in none of the places.  A label's name tells with '/' what it is
 * inside.  The unread count of a label is asked for one label at a time, so
 * only the inbox, the junk and the first labels by name are asked.
 */

#include "userland/desktop/mailsync/gmail.h"

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/mailsync/gmail-internal.h"
#include "userland/desktop/mailsync/gmail-json.h"
#include "userland/desktop/mailsync/mailbox.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GM_DEFAULT_BASE		"https://gmail.googleapis.com"

/* The most bytes of one reply. */
#define GM_OUTPUT_MAX		(8U * 1024U * 1024U)

/* What a message can have done to it here: nothing is removed for good. */
#define GM_CAN			(MB_CAN_MOVE | MB_CAN_SEARCH)

/* The service's own places that are folders, and the archive. */
#define GM_PLACES		5U

/* The most labels of the user's that are shown, and how many have their unread count asked. */
#define GM_LABELS_MAX		(MB_FOLDERS_MAX - GM_PLACES - 1U)
#define GM_UNREAD_MAX		30U

/* A place of the service's: the label, the folder's name and its part. */
struct gm_place {
	const char *id;
	const char *name;
	enum mb_role role;
};

/* One folder as it was listed. */
struct gm_listed {
	struct mb_folder folder;	/* its id and name are owned */
	char *full;			/* a label of the user's: its whole name, owned; NULL for a place */
};

/* The folders listed so far. */
struct gm_list {
	struct gm_listed *entries;
	size_t count;
	size_t room;
	struct gm_listed **named;	/* the user's labels by their whole name */
	size_t named_count;
};

/* A part of a name that is looked for. */
struct gm_prefix {
	const char *text;
	size_t length;
};

static const struct gm_place gm_places[GM_PLACES] = {
	{ "INBOX", "Inbox", MB_ROLE_INBOX },
	{ "SENT", "Sent", MB_ROLE_SENT },
	{ "DRAFT", "Drafts", MB_ROLE_DRAFTS },
	{ "TRASH", "Trash", MB_ROLE_TRASH },
	{ "SPAM", "Junk", MB_ROLE_JUNK }
};

/* The one head a request that writes JSON has. */
static const struct ol_header gm_headers_json[] = {
	{ "Content-Type", "application/json" }
};

static int gm_open(const char *base, void **state);
static void gm_close(void *state);
static void gm_folders(struct mail_line *line, struct ol_outcome *outcome);
static unsigned gm_classify(const struct ol_call *call, const struct ol_reply *reply, const char *word, unsigned kind);
static void list_clear(struct gm_list *list);
static int list_add(struct gm_list *list, const char *id, const char *name, enum mb_role role, int user);
static int list_has(const struct gm_list *list, const char *id);
static int labels_take(struct gm_list *list, struct mj_value *labels);
static int labels_named(struct gm_list *list);
static int names_compare(const void *left, const void *right);
static int prefix_compare(const void *key, const void *element);
static int labels_nest(struct gm_list *list);
static void unread_ask(struct mail_line *line, struct gm_list *list, struct ol_outcome *outcome);
static void unread_one(struct mail_line *line, struct gm_listed *entry, struct ol_outcome *outcome);
static int folders_forget_gone(struct ol_db *db, const struct mb_folder *folders, size_t count);
static int table_update(struct mail_line *line, const struct gm_list *list);

static const struct mail_remote gm_table = {
	"gmail",
	gm_open,
	gm_close,
	gm_folders,
	"90d25;v1",
	gm_page,
	gm_body,
	gm_search,
	gm_read,
	gm_move,
	NULL,		/* remove */
	gm_where,
	NULL		/* sender */
};

/*
 * Gmail, for accounts of Google.
 */
const struct mail_remote *
gm_remote(void)
{
	/* The one table of this service. */
	return &gm_table;
}

/*
 * Makes a URL from the service's address and the rest.
 *
 * EMSGSIZE when it does not fit in room or in a request.
 */
int
gm_url(
	const struct mail_line *line,
	char *url,
	size_t room,
	const char *format,
	...)
{
	const struct gm_state *state;
	va_list arguments;
	int head;
	int rest;

	/* Starts with the address. */
	state = line->state;
	head = snprintf(url, room, "%s", state->base);
	if (head < 0 || (size_t)head >= room)
		return EMSGSIZE;

	/* Adds the rest. */
	va_start(arguments, format);
	rest = vsnprintf(url + head, room - (size_t)head, format, arguments);
	va_end(arguments);
	if (rest < 0 || (size_t)rest >= room - (size_t)head)
		return EMSGSIZE;
	if ((size_t)head + (size_t)rest > OL_HTTP_URL_MAX)
		return EMSGSIZE;

	/* Succeeded: the URL is whole. */
	return 0;
}

/*
 * Starts a call: a GET that counts cost against the minute's limit.
 */
void
gm_call_begin(
	const struct mail_line *line,
	struct ol_call *call,
	const char *url,
	unsigned flags,
	unsigned cost)
{
	/* The session adds the token; the service needs no header of ours. */
	memset(call, 0, sizeof(*call));
	ol_request_init(&call->request);
	call->request.method = "GET";
	call->request.url = url;
	call->request.cancel = line->cancel;
	call->flags = flags;
	call->cost = cost;
	call->classify = gm_classify;
}

/*
 * Makes a call one that writes JSON.  The session does not make it a second
 * time: a cut answer is OL_UNKNOWN.
 */
void
gm_call_write(
	struct ol_call *call,
	const char *method,
	const char *body,
	size_t length)
{
	call->request.method = method;
	call->request.body = body;
	call->request.body_length = length;
	call->request.headers = gm_headers_json;
	call->request.header_count = 1U;
	call->flags |= OL_CALL_WRITE;
}

/*
 * Makes one GET to the service.
 *
 * *root is the caller's JSON object on OL_DONE, else NULL.  The body of the
 * reply is released here in every case.  An account without a mailbox is
 * told with the word "no_mailbox".
 */
void
gm_get(
	struct mail_line *line,
	const char *url,
	unsigned flags,
	unsigned cost,
	struct mj_value **root,
	struct ol_outcome *outcome)
{
	struct ol_call call;
	struct mj_value *parsed;
	int differs;
	int error;

	/* Nothing is given unless the request succeeds. */
	*root = NULL;

	/* Asks. */
	gm_call_begin(line, &call, url, flags, cost);
	call.request.output_max = GM_OUTPUT_MAX;
	ol_session_call(line->session, line->http, &call, outcome);
	if (outcome->kind != OL_DONE) {
		ol_reply_clear(&outcome->reply);
		if (outcome->kind == OL_DENIED) {
			differs = strcmp(outcome->word, "failedPrecondition");
			if (differs == 0)
				(void)snprintf(outcome->word, sizeof(outcome->word), "%s", "no_mailbox");
		}
		return;
	}

	/* The answer is a JSON object. */
	parsed = NULL;
	error = EINVAL;
	if (outcome->reply.body != NULL)
		error = ol_json_parse(outcome->reply.body, outcome->reply.length, &parsed);
	ol_reply_clear(&outcome->reply);
	if (error == ENOMEM) {
		outcome->kind = OL_FAILED;
		return;
	}
	if (error != 0 || parsed->type != MJ_OBJECT) {
		mj_free(parsed);
		outcome->kind = OL_BROKEN;
		return;
	}

	/* Succeeded: the caller owns the object. */
	*root = parsed;
}

/*
 * Gives an outcome that is not a request's own.
 */
void
gm_outcome_end(
	struct ol_outcome *outcome,
	unsigned kind,
	const char *word)
{
	/* The reply was released where it was read. */
	ol_reply_clear(&outcome->reply);
	outcome->kind = kind;
	(void)snprintf(outcome->word, sizeof(outcome->word), "%s", word);
}

/*
 * Writes text for a URL: all but A-Z a-z 0-9 - . _ ~ as %XX.  EMSGSIZE when
 * it does not fit.
 */
int
gm_encode(
	const char *text,
	char *encoded,
	size_t room)
{
	static const char digits[] = "0123456789ABCDEF";
	unsigned char byte;
	size_t used;
	size_t at;
	int plain;

	/* One byte after another, with room for the end. */
	used = 0U;
	for (at = 0U; text[at] != '\0'; at++) {
		byte = (unsigned char)text[at];
		plain = (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || (byte >= '0' && byte <= '9') ||
			byte == '-' || byte == '.' || byte == '_' || byte == '~';
		if (plain) {
			if (used + 1U >= room)
				return EMSGSIZE;
			encoded[used] = (char)byte;
			used++;
			continue;
		}
		if (used + 3U >= room)
			return EMSGSIZE;
		encoded[used] = '%';
		encoded[used + 1U] = digits[byte >> 4];
		encoded[used + 2U] = digits[byte & 0x0fU];
		used += 3U;
	}
	if (used >= room)
		return EMSGSIZE;
	encoded[used] = '\0';

	/* Succeeded: the text can go into a URL. */
	return 0;
}

/* Keeps the service's address for an account. */
static int
gm_open(
	const char *base,
	void **state)
{
	struct gm_state *gmail;
	size_t length;
	int error;

	/* Takes the service's own address unless another is given. */
	if (state == NULL)
		return EINVAL;
	*state = NULL;
	if (base == NULL || base[0] == '\0')
		base = GM_DEFAULT_BASE;

	/* Takes it without slashes at the end. */
	length = strlen(base);
	while (length > 0U && base[length - 1U] == '/')
		length--;
	if (length == 0U)
		return EINVAL;
	gmail = calloc(1U, sizeof(*gmail));
	if (gmail == NULL)
		return ENOMEM;
	gmail->base = strndup(base, length);
	if (gmail->base == NULL) {
		free(gmail);
		return ENOMEM;
	}
	error = gm_known_new(&gmail->known);
	if (error != 0) {
		free(gmail->base);
		free(gmail);
		return error;
	}

	/* Succeeded: the caller owns the state until close. */
	*state = gmail;
	return 0;
}

/* Releases what open made. */
static void
gm_close(
	void *state)
{
	struct gm_state *gmail;

	/* Nothing was opened. */
	if (state == NULL)
		return;

	/* Releases the address, what is known and the state. */
	gmail = state;
	gm_known_free(gmail->known);
	free(gmail->base);
	free(gmail);
}

/* Makes the table's folders those of the service. */
static void
gm_folders(
	struct mail_line *line,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	struct gm_list list;
	struct mj_value *root;
	struct mj_value *labels;
	int inbox;
	int error;

	/* Nothing is held yet. */
	memset(outcome, 0, sizeof(*outcome));
	memset(&list, 0, sizeof(list));
	root = NULL;

	/* The labels of the mailbox. */
	error = gm_url(line, url, sizeof(url), GM_USER "/labels");
	if (error != 0) {
		gm_outcome_end(outcome, OL_FAILED, "");
		goto out;
	}
	gm_get(line, url, 0U, GM_COST_SMALL, &root, outcome);
	if (outcome->kind != OL_DONE)
		goto out;
	labels = ol_json_array(root, "labels");
	if (labels == NULL) {
		gm_outcome_end(outcome, OL_BROKEN, "");
		goto out;
	}
	error = labels_take(&list, labels);
	if (error != 0) {
		gm_outcome_end(outcome, OL_FAILED, "");
		goto out;
	}

	/* A list without an inbox is a mistake of the service: nothing changes. */
	inbox = list_has(&list, "INBOX");
	if (!inbox) {
		gm_outcome_end(outcome, OL_BROKEN, "");
		goto out;
	}

	/* What is inside what, then the unread counts. */
	error = labels_named(&list);
	if (error == 0)
		error = labels_nest(&list);
	if (error != 0) {
		gm_outcome_end(outcome, OL_FAILED, "");
		goto out;
	}
	unread_ask(line, &list, outcome);
	if (outcome->kind != OL_DONE)
		goto out;

	/* The archive, and the table follows the list. */
	error = list_add(&list, GM_ARCHIVE, "Archive", MB_ROLE_ARCHIVE, 0);
	if (error == 0)
		error = table_update(line, &list);
	if (error != 0) {
		gm_outcome_end(outcome, OL_FAILED, "");
		goto out;
	}
	gm_outcome_end(outcome, OL_DONE, "");

out:
	mj_free(root);
	list_clear(&list);
}

/*
 * What the service's words mean where the session's own reading is not enough:
 * the day's limit is a wait, and an account that cannot use Gmail is denied.
 */
static unsigned
gm_classify(
	const struct ol_call *call,
	const struct ol_reply *reply,
	const char *word,
	unsigned kind)
{
	int differs;

	/* The call tells nothing that matters here. */
	(void)call;
	if (kind == OL_DENIED && reply->status == 403) {
		differs = strcmp(word, "dailyLimitExceeded");
		if (differs == 0)
			return OL_WAIT;
	}
	if (kind == OL_REFUSED && reply->status == 400) {
		differs = strcmp(word, "failedPrecondition");
		if (differs == 0)
			return OL_DENIED;
	}

	/* Succeeded: the session's reading stands. */
	return kind;
}

/* Releases a list and what its folders own. */
static void
list_clear(
	struct gm_list *list)
{
	size_t at;

	/* Releases each folder's texts, then the lists. */
	for (at = 0U; at < list->count; at++) {
		free(list->entries[at].folder.id);
		free(list->entries[at].folder.name);
		free(list->entries[at].full);
	}
	free(list->entries);
	free(list->named);
	memset(list, 0, sizeof(*list));
}

/* Adds a folder with copies of its id and name; a label of the user's keeps its whole name too. */
static int
list_add(
	struct gm_list *list,
	const char *id,
	const char *name,
	enum mb_role role,
	int user)
{
	struct gm_listed *entries;
	struct gm_listed *entry;
	size_t room;

	/* Makes room. */
	if (list->count == list->room) {
		room = list->room * 2U + 16U;
		entries = realloc(list->entries, room * sizeof(*entries));
		if (entries == NULL)
			return ENOMEM;
		list->entries = entries;
		list->room = room;
	}

	/* Takes copies; list_clear releases what was taken before a failure. */
	entry = &list->entries[list->count];
	memset(entry, 0, sizeof(*entry));
	entry->folder.role = role;
	entry->folder.unread = -1;
	list->count++;
	entry->folder.id = strdup(id);
	if (entry->folder.id == NULL)
		return ENOMEM;
	entry->folder.name = strdup(name);
	if (entry->folder.name == NULL)
		return ENOMEM;
	if (user) {
		entry->full = strdup(name);
		if (entry->full == NULL)
			return ENOMEM;
	}

	/* Succeeded: the list owns the folder. */
	return 0;
}

/* Tells whether a folder of this id is listed already. */
static int
list_has(
	const struct gm_list *list,
	const char *id)
{
	size_t at;
	int differs;

	for (at = 0U; at < list->count; at++) {
		differs = strcmp(list->entries[at].folder.id, id);
		if (differs == 0)
			return 1;
	}

	/* Succeeded: it is not listed. */
	return 0;
}

/*
 * The places of the service, even hidden, and the user's labels that are not
 * hidden; the other labels of the service are no folders.
 */
static int
labels_take(
	struct gm_list *list,
	struct mj_value *labels)
{
	struct mj_value *element;
	const struct gm_place *place;
	const char *id;
	const char *name;
	const char *type;
	const char *shown;
	size_t users;
	size_t at;
	int good;
	int listed;
	int differs;
	int error;

	/* One label after another. */
	users = 0U;
	for (element = labels->child; element != NULL; element = element->next) {
		id = ol_json_text(element, "id");
		good = gm_id_good(id);
		if (!good)
			continue;
		listed = list_has(list, id);
		if (listed)
			continue;

		/* A place of the service's has its own name and part. */
		place = NULL;
		for (at = 0U; at < GM_PLACES; at++) {
			differs = strcmp(id, gm_places[at].id);
			if (differs == 0)
				place = &gm_places[at];
		}
		if (place != NULL) {
			error = list_add(list, id, place->name, place->role, 0);
			if (error != 0)
				return error;
			continue;
		}

		/* A label of the user's that the service shows. */
		type = ol_json_text(element, "type");
		name = ol_json_text(element, "name");
		if (type == NULL || name == NULL || name[0] == '\0')
			continue;
		differs = strcmp(type, "user");
		if (differs != 0)
			continue;
		shown = ol_json_text(element, "labelListVisibility");
		if (shown != NULL) {
			differs = strcmp(shown, "labelHide");
			if (differs == 0)
				continue;
		}
		differs = strcmp(id, GM_ARCHIVE);
		if (differs == 0 || users >= GM_LABELS_MAX)
			continue;
		error = list_add(list, id, name, MB_ROLE_NONE, 1);
		if (error != 0)
			return error;
		users++;
	}

	/* Succeeded: the labels that are folders are listed. */
	return 0;
}

/* Orders the user's labels by their whole names. */
static int
labels_named(
	struct gm_list *list)
{
	size_t at;

	/* Room for every entry. */
	list->named = calloc(list->count + 1U, sizeof(*list->named));
	if (list->named == NULL)
		return ENOMEM;

	/* The user's, by name. */
	list->named_count = 0U;
	for (at = 0U; at < list->count; at++) {
		if (list->entries[at].full == NULL)
			continue;
		list->named[list->named_count] = &list->entries[at];
		list->named_count++;
	}
	qsort(list->named, list->named_count, sizeof(*list->named), names_compare);

	/* Succeeded: they can be looked up by name. */
	return 0;
}

/* The order of two of the user's labels. */
static int
names_compare(
	const void *left,
	const void *right)
{
	const struct gm_listed *const *first;
	const struct gm_listed *const *second;
	int order;

	first = left;
	second = right;
	order = strcmp((*first)->full, (*second)->full);
	return order;
}

/* Compares a part of a name with a label's whole name. */
static int
prefix_compare(
	const void *key,
	const void *element)
{
	const struct gm_prefix *prefix;
	const struct gm_listed *const *entry;
	int order;

	/* A name that goes on after the part is after it. */
	prefix = key;
	entry = element;
	order = strncmp(prefix->text, (*entry)->full, prefix->length);
	if (order != 0)
		return order;
	if ((*entry)->full[prefix->length] != '\0')
		return -1;

	/* The whole name is the part. */
	return 0;
}

/* Puts each label inside the longest listed label its name starts with, and names it by the rest. */
static int
labels_nest(
	struct gm_list *list)
{
	struct gm_listed *entry;
	struct gm_listed *const *found;
	struct gm_prefix prefix;
	char *rest;
	size_t at;
	size_t cut;

	/* Each of the user's, at each '/' from the last. */
	for (at = 0U; at < list->named_count; at++) {
		entry = list->named[at];
		for (cut = strlen(entry->full); cut > 1U; cut--) {
			if (entry->full[cut - 1U] != '/' || entry->full[cut] == '\0')
				continue;
			prefix.text = entry->full;
			prefix.length = cut - 1U;
			found = bsearch(&prefix, list->named, list->named_count, sizeof(*list->named), prefix_compare);
			if (found == NULL)
				continue;

			/* The parent is found: the name is what comes after it. */
			rest = strdup(entry->full + cut);
			if (rest == NULL)
				return ENOMEM;
			free(entry->folder.name);
			entry->folder.name = rest;
			(void)mb_stream((*found)->folder.id, entry->folder.parent);
			break;
		}
	}

	/* Succeeded: every label is in its place. */
	return 0;
}

/* The unread counts of the inbox, the junk and the first of the user's labels by name. */
static void
unread_ask(
	struct mail_line *line,
	struct gm_list *list,
	struct ol_outcome *outcome)
{
	static const char *const asked[2] = { "INBOX", "SPAM" };
	size_t at;
	size_t place;
	int differs;

	/* The two places first. */
	for (place = 0U; place < 2U; place++) {
		for (at = 0U; at < list->count; at++) {
			differs = strcmp(list->entries[at].folder.id, asked[place]);
			if (differs != 0)
				continue;
			unread_one(line, &list->entries[at], outcome);
			if (outcome->kind != OL_DONE)
				return;
		}
	}

	/* Then the user's. */
	for (at = 0U; at < list->named_count && at < GM_UNREAD_MAX; at++) {
		unread_one(line, list->named[at], outcome);
		if (outcome->kind != OL_DONE)
			return;
	}

	/* Succeeded: the counts that can be told are. */
	gm_outcome_end(outcome, OL_DONE, "");
}

/* One label's unread count; a label gone since it was listed has none. */
static void
unread_one(
	struct mail_line *line,
	struct gm_listed *entry,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	struct mj_value *root;
	int64_t number;
	int error;

	error = gm_url(line, url, sizeof(url), GM_USER "/labels/%s", entry->folder.id);
	if (error != 0) {
		gm_outcome_end(outcome, OL_FAILED, "");
		return;
	}

	root = NULL;
	gm_get(line, url, 0U, GM_COST_SMALL, &root, outcome);
	if (outcome->kind == OL_MISSING) {
		entry->folder.unread = -1;
		gm_outcome_end(outcome, OL_DONE, "");
		return;
	}
	if (outcome->kind != OL_DONE)
		return;
	error = ol_json_integer(root, "messagesUnread", &number);
	if (error == 0 && number >= 0)
		entry->folder.unread = number;
	mj_free(root);
}

/*
 * Forgets the mail of each folder that is not among folders.  Its record is
 * removed after, so that a stop between the two is taken up again.
 */
static int
folders_forget_gone(
	struct ol_db *db,
	const struct mb_folder *folders,
	size_t count)
{
	struct mb_folder *old;
	size_t old_count;
	size_t at;
	size_t found;
	int compare;
	int error;

	/* The folders the table has now. */
	old = NULL;
	old_count = 0U;
	error = mb_folders_read(db, &old, &old_count);
	if (error != 0)
		return error;

	/* Each one that is gone. */
	for (at = 0U; at < old_count && error == 0; at++) {
		for (found = 0U; found < count; found++) {
			compare = strcmp(old[at].stream, folders[found].stream);
			if (compare == 0)
				break;
		}
		if (found == count)
			error = ol_sync_forget(db, old[at].stream);
	}
	mb_folders_free(old, old_count);
	return error;
}

/* Writes the folders and what can be done in one commit. */
static int
table_update(
	struct mail_line *line,
	const struct gm_list *list)
{
	struct mb_folder *folders;
	struct ol_batch *batch;
	size_t at;
	unsigned can;
	unsigned wanted;
	int error;

	/* The folders; their texts stay the list's, and each is known by its stream. */
	folders = calloc(list->count + 1U, sizeof(*folders));
	if (folders == NULL)
		return ENOMEM;
	error = 0;
	for (at = 0U; at < list->count && error == 0; at++) {
		folders[at] = list->entries[at].folder;
		error = mb_stream(folders[at].id, folders[at].stream);
	}

	/* The mail of folders that are gone goes before their records. */
	batch = NULL;
	if (error == 0)
		error = folders_forget_gone(line->db, folders, list->count);
	if (error == 0)
		error = ol_batch_new(&batch);
	if (error == 0)
		error = mb_folders_put(line->db, batch, folders, list->count);

	/* While mail cannot be marked read or moved here, moving is not offered to the window. */
	wanted = GM_CAN;
	if (gm_table.read == NULL || gm_table.move == NULL)
		wanted &= ~MB_CAN_MOVE;

	/* What can be done is written when the table tells something else. */
	can = 0U;
	if (error == 0) {
		error = mb_can_read(line->db, &can);
		if (error == EINVAL) {
			can = 0U;
			error = 0;
		}
	}
	if (error == 0 && can != wanted)
		error = mb_can_put(batch, wanted);
	if (error == 0)
		error = ol_db_commit(line->db, batch);

	ol_batch_free(batch);
	free(folders);
	return error;
}

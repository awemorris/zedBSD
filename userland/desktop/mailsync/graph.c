/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Mail kept by Microsoft Graph, behind struct mail_remote (remote.h): how the
 * adapter is opened, how a request is made, and the list of folders.  The
 * messages of a folder are read by graph-read.c, and one message whole by
 * graph-fetch.c.
 *
 * A folder's part (inbox, sent items, ...) is known by its id, not by its
 * name, which is in the user's language.  The ids of the parts are asked for
 * one by one and kept in the table for thirty days.
 */

#include "userland/desktop/mailsync/graph.h"

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/mailsync/graph-internal.h"
#include "userland/desktop/mailsync/graph-json.h"
#include "userland/desktop/mailsync/mailbox.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MG_DEFAULT_BASE		"https://graph.microsoft.com/v1.0"

/* One header asks for ids that stay when a message is moved, and for the page size. */
#define MG_PREFER		"IdType=\"ImmutableId\", odata.maxpagesize=100"

/* The most bytes of one reply. */
#define MG_OUTPUT_MAX		(8U * 1024U * 1024U)

/* The record of the ids of the parts, and how long it serves. */
#define MG_ROLES_KEY		"k/graph"
#define MG_ROLES_VERSION	1
#define MG_ROLES_AGE		(30LL * 24LL * 3600LL)

/* How deep folders are read; the top ones are at depth 1. */
#define MG_DEPTH_MAX		10U

/* The fields of a folder that are read. */
#define MG_FOLDER_SELECT	"$select=id,displayName,parentFolderId,childFolderCount,unreadItemCount"

/* What a message can have done to it here. */
#define MG_CAN			(MB_CAN_REMOVE | MB_CAN_MOVE | MB_CAN_SEARCH)

/* The parts the service names; the outbox is one that is not shown. */
#define MG_ROLES		7U
#define MG_OUTBOX		6U

/* The ids of the parts; NULL where the service has no such folder. */
struct mg_roles {
	char *ids[MG_ROLES];
};

/* One folder as it was listed. */
struct mg_listed {
	struct mb_folder folder;	/* its id and name are owned */
	char *parent_id;		/* owned; NULL: none */
	int64_t children;
	unsigned depth;
	int hidden;
};

/* The folders listed so far. */
struct mg_list {
	struct mg_listed *entries;
	size_t count;
	size_t room;
};

static const char *const mg_role_names[MG_ROLES] = {
	"inbox", "sentitems", "drafts", "archive", "deleteditems", "junkemail", "outbox"
};

static const enum mb_role mg_role_parts[MG_ROLES] = {
	MB_ROLE_INBOX, MB_ROLE_SENT, MB_ROLE_DRAFTS, MB_ROLE_ARCHIVE, MB_ROLE_TRASH, MB_ROLE_JUNK, MB_ROLE_NONE
};

static int graph_open(const char *base, void **state);
static void graph_close(void *state);
static void graph_folders(struct mail_line *line, struct ol_outcome *outcome);
static void outcome_end(struct ol_outcome *outcome, unsigned kind, const char *word);
static void roles_clear(struct mg_roles *roles);
static int roles_load(struct ol_db *db, int64_t now, struct mg_roles *roles, int *stored);
static int roles_save(struct ol_batch *batch, int64_t now, const struct mg_roles *roles);
static void roles_fetch(struct mail_line *line, struct mg_roles *roles, struct ol_outcome *outcome);
static void list_clear(struct mg_list *list);
static int list_has(const struct mg_list *list, const char *id);
static int list_add(struct mg_list *list, struct mb_folder *folder, const char *parent_id, int64_t children, unsigned depth);
static void list_pages(struct mail_line *line, struct mg_list *list, char *url, unsigned depth, struct ol_outcome *outcome);
static void list_folders(struct mail_line *line, struct mg_list *list, struct ol_outcome *outcome);
static int list_assign(struct mg_list *list, const struct mg_roles *roles);
static int folders_forget_gone(struct ol_db *db, const struct mb_folder *folders, size_t count);
static int table_update(struct mail_line *line, const struct mg_list *list, const struct mg_roles *roles, int fresh);

/*
 * The head of every request (MG_PREFER), and with it what a body is.  A single
 * request without it would mix in ids of another form.
 */
static const struct ol_header graph_headers_plain[] = {
	{ "Prefer", MG_PREFER }
};
static const struct ol_header graph_headers_json[] = {
	{ "Prefer", MG_PREFER },
	{ "Content-Type", "application/json" }
};
static const struct ol_header graph_headers_mime[] = {
	{ "Prefer", MG_PREFER },
	{ "Content-Type", "text/plain" }
};

static const struct mail_remote mg_table = {
	"graph",
	graph_open,
	graph_close,
	graph_folders,
	"90d50;v1",
	mg_page,
	mg_body,
	mg_search,
	mg_read,
	mg_move,
	mg_remove,
	mg_where,
	NULL		/* sender */
};

/*
 * Microsoft Graph, for accounts of a company or a school and for personal
 * ones.
 */
const struct mail_remote *
mg_remote(void)
{
	/* The one table of this service. */
	return &mg_table;
}

/*
 * Gives the time the line tells, in seconds since 1970.
 */
int64_t
mail_line_now(
	const struct mail_line *line)
{
	int64_t now;

	/* A line may carry its own clock. */
	if (line->now != NULL) {
		now = line->now();
		return now;
	}

	/* Succeeded: the clock of the machine. */
	now = (int64_t)time(NULL);
	return now;
}

/*
 * Makes a URL from the service's address and the rest.
 *
 * EMSGSIZE when it does not fit in room or in a request.
 */
int
mg_url(
	const struct mail_line *line,
	char *url,
	size_t room,
	const char *format,
	...)
{
	const struct mg_state *state;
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
 * Starts a call: a GET with the one head every request of Graph has.
 */
void
mg_call_begin(
	const struct mail_line *line,
	struct ol_call *call,
	const char *url,
	unsigned flags)
{
	memset(call, 0, sizeof(*call));
	ol_request_init(&call->request);
	call->request.method = "GET";
	call->request.url = url;
	call->request.headers = graph_headers_plain;
	call->request.header_count = 1U;
	call->request.cancel = line->cancel;
	call->flags = flags;
	call->cost = 1U;
}

/*
 * Makes a call one that writes.  The session does not make it a second time: a
 * cut answer is OL_UNKNOWN.  body NULL sends none.
 */
void
mg_call_write(
	struct ol_call *call,
	const char *method,
	unsigned type,
	const void *body,
	size_t length)
{
	call->request.method = method;
	call->request.body = body;
	call->request.body_length = length;
	call->flags |= OL_CALL_WRITE;

	/* Without a body the head stays as it is. */
	if (body == NULL)
		return;
	call->request.headers = graph_headers_json;
	if (type == MG_BODY_MIME)
		call->request.headers = graph_headers_mime;
	call->request.header_count = 2U;
}

/*
 * Makes one GET to the service.
 *
 * *root is the caller's JSON object on OL_DONE, else NULL.  The body of the
 * reply is released here in every case.
 */
void
mg_get(
	struct mail_line *line,
	const char *url,
	unsigned flags,
	struct mj_value **root,
	struct ol_outcome *outcome)
{
	struct ol_call call;
	struct mj_value *parsed;
	int error;

	/* Nothing is given unless the request succeeds. */
	*root = NULL;

	/* Asks with the one header every request has. */
	mg_call_begin(line, &call, url, flags);
	call.request.output_max = MG_OUTPUT_MAX;
	ol_session_call(line->session, line->http, &call, outcome);
	if (outcome->kind != OL_DONE) {
		ol_reply_clear(&outcome->reply);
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

/* Keeps the service's address for an account. */
static int
graph_open(
	const char *base,
	void **state)
{
	struct mg_state *graph;
	size_t length;

	/* Takes the service's own address unless another is given. */
	if (state == NULL)
		return EINVAL;
	*state = NULL;
	if (base == NULL || base[0] == '\0')
		base = MG_DEFAULT_BASE;

	/* Takes it without slashes at the end. */
	length = strlen(base);
	while (length > 0U && base[length - 1U] == '/')
		length--;
	if (length == 0U)
		return EINVAL;
	graph = calloc(1U, sizeof(*graph));
	if (graph == NULL)
		return ENOMEM;
	graph->base = strndup(base, length);
	if (graph->base == NULL) {
		free(graph);
		return ENOMEM;
	}

	/* Succeeded: the caller owns the state until close. */
	*state = graph;
	return 0;
}

/* Releases what open made. */
static void
graph_close(
	void *state)
{
	struct mg_state *graph;

	/* Nothing was opened. */
	if (state == NULL)
		return;

	/* Releases the address and the state. */
	graph = state;
	free(graph->base);
	free(graph);
}

/* Makes the table's folders those of the service. */
static void
graph_folders(
	struct mail_line *line,
	struct ol_outcome *outcome)
{
	struct mg_roles roles;
	struct mg_list list;
	int64_t now;
	int stored;
	int fresh;
	int inbox;
	int error;

	/* Nothing is held yet. */
	memset(outcome, 0, sizeof(*outcome));
	memset(&roles, 0, sizeof(roles));
	memset(&list, 0, sizeof(list));
	now = mail_line_now(line);

	/* The ids of the parts come from the table while they are new enough. */
	stored = 0;
	error = roles_load(line->db, now, &roles, &stored);
	if (error != 0) {
		outcome_end(outcome, OL_FAILED, "");
		goto out;
	}
	fresh = 0;
	if (!stored) {
		roles_fetch(line, &roles, outcome);
		if (outcome->kind != OL_DONE)
			goto out;
		fresh = 1;
	}

	/* The folders, every one of them or none. */
	list_folders(line, &list, outcome);
	if (outcome->kind != OL_DONE)
		goto out;

	/* Ids kept from before may be old: without an inbox they are asked for once more. */
	inbox = list_assign(&list, &roles);
	if (!inbox && !fresh) {
		roles_clear(&roles);
		roles_fetch(line, &roles, outcome);
		if (outcome->kind != OL_DONE)
			goto out;
		fresh = 1;
		inbox = list_assign(&list, &roles);
	}

	/* A list without an inbox is a mistake of the service: nothing changes. */
	if (!inbox) {
		outcome_end(outcome, OL_BROKEN, "");
		goto out;
	}

	/* The table follows the list. */
	error = table_update(line, &list, &roles, fresh);
	if (error != 0) {
		outcome_end(outcome, OL_FAILED, "");
		goto out;
	}
	outcome_end(outcome, OL_DONE, "");

out:
	roles_clear(&roles);
	list_clear(&list);
}

/* Gives an outcome that is not a request's own. */
static void
outcome_end(
	struct ol_outcome *outcome,
	unsigned kind,
	const char *word)
{
	/* The reply was released where it was read. */
	ol_reply_clear(&outcome->reply);
	outcome->kind = kind;
	(void)snprintf(outcome->word, sizeof(outcome->word), "%s", word);
}

/* Releases the ids of the parts. */
static void
roles_clear(
	struct mg_roles *roles)
{
	size_t at;

	/* Releases each id and forgets it. */
	for (at = 0U; at < MG_ROLES; at++) {
		free(roles->ids[at]);
		roles->ids[at] = NULL;
	}
}

/* Reads the ids of the parts from the table; stored is 0 when they are to be asked for again. */
static int
roles_load(
	struct ol_db *db,
	int64_t now,
	struct mg_roles *roles,
	int *stored)
{
	struct mj_value *root;
	struct mj_value *ids;
	const char *id;
	void *value;
	size_t length;
	size_t id_length;
	size_t at;
	int64_t version;
	int64_t saved;
	int error;

	/* No record means they were never asked for. */
	*stored = 0;
	value = NULL;
	length = 0U;
	error = ol_db_get(db, MG_ROLES_KEY, &value, &length);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* A broken record is replaced, not trusted. */
	root = NULL;
	error = ol_json_parse(value, length, &root);
	free(value);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;

	/* It serves in this version and for thirty days. */
	version = 0;
	error = ol_json_integer(root, "v", &version);
	if (error != 0 || version != MG_ROLES_VERSION)
		goto done;
	saved = 0;
	error = ol_json_integer(root, "at", &saved);
	if (error != 0)
		goto done;
	saved = ol_time_read(saved, now);
	if (saved < now - MG_ROLES_AGE)
		goto done;
	ids = ol_json_object(root, "roles");
	if (ids == NULL)
		goto done;

	/* Takes the ids it has. */
	for (at = 0U; at < MG_ROLES; at++) {
		id = ol_json_text(ids, mg_role_names[at]);
		if (id == NULL || id[0] == '\0')
			continue;
		id_length = strlen(id);
		if (id_length > MG_ID_MAX)
			continue;
		roles->ids[at] = strdup(id);
		if (roles->ids[at] == NULL) {
			mj_free(root);
			return ENOMEM;
		}
	}
	*stored = 1;

done:
	mj_free(root);
	return 0;
}

/* Puts the record of the ids of the parts into the batch. */
static int
roles_save(
	struct ol_batch *batch,
	int64_t now,
	const struct mg_roles *roles)
{
	struct mj_value *root;
	struct mj_value *ids;
	char *value;
	size_t length;
	size_t at;
	int error;

	/* The head of the record. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	value = NULL;
	length = 0U;
	error = ol_json_set_integer(root, "v", MG_ROLES_VERSION);
	if (error == 0)
		error = ol_json_set_integer(root, "at", now);
	if (error != 0)
		goto out;

	/* The ids the service has. */
	ids = mj_new(MJ_OBJECT);
	if (ids == NULL) {
		error = ENOMEM;
		goto out;
	}
	error = mj_attach(root, "roles", ids);
	if (error != 0) {
		mj_free(ids);
		goto out;
	}
	for (at = 0U; at < MG_ROLES && error == 0; at++) {
		if (roles->ids[at] != NULL)
			error = ol_json_set_text(ids, mg_role_names[at], roles->ids[at]);
	}

	/* Writes it under its key. */
	if (error == 0)
		error = ol_json_write(root, &value, &length);
	if (error == 0)
		error = ol_batch_put(batch, MG_ROLES_KEY, value, length);
	free(value);

out:
	mj_free(root);
	return error;
}

/* Asks the service for the id of each part; a part it does not have stays NULL. */
static void
roles_fetch(
	struct mail_line *line,
	struct mg_roles *roles,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	struct mj_value *root;
	const char *id;
	size_t id_length;
	size_t at;
	int error;

	/* One request for each part. */
	for (at = 0U; at < MG_ROLES; at++) {
		error = mg_url(line, url, sizeof(url), "/me/mailFolders/%s?$select=id", mg_role_names[at]);
		if (error != 0) {
			outcome_end(outcome, OL_FAILED, "");
			return;
		}

		root = NULL;
		mg_get(line, url, 0U, &root, outcome);
		if (outcome->kind == OL_MISSING)
			continue;
		if (outcome->kind != OL_DONE)
			return;

		/* A reply without an id is not this service's. */
		id = ol_json_text(root, "id");
		id_length = 0U;
		if (id != NULL)
			id_length = strlen(id);
		if (id_length == 0U || id_length > MG_ID_MAX) {
			mj_free(root);
			outcome_end(outcome, OL_BROKEN, "");
			return;
		}
		roles->ids[at] = strdup(id);
		mj_free(root);
		if (roles->ids[at] == NULL) {
			outcome_end(outcome, OL_FAILED, "");
			return;
		}
	}

	/* Succeeded: every part was asked for. */
	outcome_end(outcome, OL_DONE, "");
}

/* Releases a list and what its folders own. */
static void
list_clear(
	struct mg_list *list)
{
	size_t at;

	/* Releases each folder's texts. */
	for (at = 0U; at < list->count; at++) {
		free(list->entries[at].folder.id);
		free(list->entries[at].folder.name);
		free(list->entries[at].parent_id);
	}
	free(list->entries);
	memset(list, 0, sizeof(*list));
}

/* Tells whether a folder of this id is listed already. */
static int
list_has(
	const struct mg_list *list,
	const char *id)
{
	size_t at;
	int compare;

	for (at = 0U; at < list->count; at++) {
		compare = strcmp(list->entries[at].folder.id, id);
		if (compare == 0)
			return 1;
	}

	/* Succeeded: it is not listed. */
	return 0;
}

/* Adds a folder to the list, which takes its id and name. */
static int
list_add(
	struct mg_list *list,
	struct mb_folder *folder,
	const char *parent_id,
	int64_t children,
	unsigned depth)
{
	struct mg_listed *entries;
	struct mg_listed *entry;
	char *parent;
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

	/* Keeps the parent's id. */
	parent = NULL;
	if (parent_id != NULL) {
		parent = strdup(parent_id);
		if (parent == NULL)
			return ENOMEM;
	}

	/* Takes the folder. */
	entry = &list->entries[list->count];
	memset(entry, 0, sizeof(*entry));
	entry->folder = *folder;
	entry->parent_id = parent;
	entry->children = children;
	entry->depth = depth;
	list->count++;
	folder->id = NULL;
	folder->name = NULL;

	/* Succeeded: the list owns the folder. */
	return 0;
}

/*
 * Reads a list of folders of one depth, page by page, starting at url.  url is
 * the caller's room, filled with each next link.
 */
static void
list_pages(
	struct mail_line *line,
	struct mg_list *list,
	char *url,
	unsigned depth,
	struct ol_outcome *outcome)
{
	const struct mg_state *state;
	struct mj_value *root;
	struct mj_value *value;
	struct mj_value *element;
	struct mb_folder folder;
	const char *parent_id;
	char *next;
	char *delta;
	int64_t children;
	unsigned kind;
	size_t pages;
	int listed;
	int error;

	state = line->state;

	/* A list has no more pages than the folders a table holds. */
	for (pages = 0U; pages < MB_FOLDERS_MAX; pages++) {
		root = NULL;
		mg_get(line, url, 0U, &root, outcome);
		if (outcome->kind != OL_DONE)
			return;
		value = ol_json_array(root, "value");
		if (value == NULL) {
			mj_free(root);
			outcome_end(outcome, OL_BROKEN, "");
			return;
		}

		/* Takes each folder that can be read and is not listed yet. */
		for (element = value->child; element != NULL && list->count < MB_FOLDERS_MAX; element = element->next) {
			error = mg_folder_read(element, &folder, &parent_id, &children);
			if (error == EINVAL)
				continue;
			if (error != 0) {
				mj_free(root);
				outcome_end(outcome, OL_FAILED, "");
				return;
			}

			listed = list_has(list, folder.id);
			if (!listed)
				error = list_add(list, &folder, parent_id, children, depth);
			free(folder.id);
			free(folder.name);
			if (error != 0) {
				mj_free(root);
				outcome_end(outcome, OL_FAILED, "");
				return;
			}
		}

		/* A link to another place is not followed and ends the whole list. */
		next = NULL;
		delta = NULL;
		error = mg_links(root, state->base, &next, &delta);
		mj_free(root);
		free(delta);
		if (error != 0) {
			free(next);
			kind = OL_FAILED;
			if (error == EBADMSG)
				kind = OL_BROKEN;
			outcome_end(outcome, kind, "");
			return;
		}
		if (next == NULL || list->count >= MB_FOLDERS_MAX) {
			free(next);
			outcome_end(outcome, OL_DONE, "");
			return;
		}

		/* mg_links keeps a link within the room of a URL. */
		(void)snprintf(url, OL_HTTP_URL_MAX + 1U, "%s", next);
		free(next);
	}

	/* The service goes on for ever. */
	outcome_end(outcome, OL_BROKEN, "");
}

/* Lists every folder, the top ones first and then the ones inside them. */
static void
list_folders(
	struct mail_line *line,
	struct mg_list *list,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char id[MG_ID_MAX * 3U + 1U];
	const struct mg_listed *entry;
	unsigned depth;
	size_t at;
	int error;

	/* The top folders. */
	error = mg_url(line, url, sizeof(url), "/me/mailFolders?$top=100&%s", MG_FOLDER_SELECT);
	if (error != 0) {
		outcome_end(outcome, OL_FAILED, "");
		return;
	}
	list_pages(line, list, url, 1U, outcome);
	if (outcome->kind == OL_MISSING) {
		/* An account without a mailbox has no list at all. */
		outcome_end(outcome, OL_DENIED, "no_mailbox");
		return;
	}
	if (outcome->kind != OL_DONE)
		return;

	/* The folders inside them go to the end of the list, which is walked on. */
	for (at = 0U; at < list->count && list->count < MB_FOLDERS_MAX; at++) {
		entry = &list->entries[at];
		if (entry->children <= 0 || entry->depth >= MG_DEPTH_MAX)
			continue;
		depth = entry->depth + 1U;
		error = mg_encode(entry->folder.id, id, sizeof(id));
		if (error == 0)
			error = mg_url(line, url, sizeof(url), "/me/mailFolders/%s/childFolders?$top=100&%s", id, MG_FOLDER_SELECT);
		if (error != 0) {
			outcome_end(outcome, OL_FAILED, "");
			return;
		}

		/* A folder gone since it was listed has none inside. */
		list_pages(line, list, url, depth, outcome);
		if (outcome->kind != OL_DONE && outcome->kind != OL_MISSING)
			return;
	}

	/* Succeeded: the list is whole. */
	outcome_end(outcome, OL_DONE, "");
}

/* Gives each listed folder its part and its parent; 1 when there is an inbox. */
static int
list_assign(
	struct mg_list *list,
	const struct mg_roles *roles)
{
	struct mg_listed *entry;
	struct mg_listed *other;
	size_t at;
	size_t part;
	size_t found;
	int compare;
	int inbox;

	/* The parts first, as a hidden folder is nobody's parent. */
	inbox = 0;
	for (at = 0U; at < list->count; at++) {
		entry = &list->entries[at];
		entry->folder.role = MB_ROLE_NONE;
		entry->hidden = 0;
		for (part = 0U; part < MG_ROLES; part++) {
			if (roles->ids[part] == NULL)
				continue;
			compare = strcmp(entry->folder.id, roles->ids[part]);
			if (compare != 0)
				continue;
			if (part == MG_OUTBOX)
				entry->hidden = 1;
			else
				entry->folder.role = mg_role_parts[part];
		}
		if (entry->folder.role == MB_ROLE_INBOX)
			inbox = 1;
	}

	/* The parent is told when it is shown too. */
	for (at = 0U; at < list->count; at++) {
		entry = &list->entries[at];
		entry->folder.parent[0] = '\0';
		if (entry->parent_id == NULL)
			continue;
		for (found = 0U; found < list->count; found++) {
			other = &list->entries[found];
			compare = strcmp(other->folder.id, entry->parent_id);
			if (compare != 0 || other->hidden)
				continue;
			(void)mb_stream(entry->parent_id, entry->folder.parent);
			break;
		}
	}

	/* Succeeded: whether there is an inbox. */
	return inbox;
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

/* Writes the folders, what can be done and the ids of the parts in one commit. */
static int
table_update(
	struct mail_line *line,
	const struct mg_list *list,
	const struct mg_roles *roles,
	int fresh)
{
	struct mb_folder *folders;
	struct ol_batch *batch;
	size_t count;
	size_t at;
	unsigned can;
	int64_t now;
	int error;

	/* The folders that are shown; their texts stay the list's. */
	folders = calloc(list->count + 1U, sizeof(*folders));
	if (folders == NULL)
		return ENOMEM;
	count = 0U;
	for (at = 0U; at < list->count; at++) {
		if (list->entries[at].hidden)
			continue;
		folders[count] = list->entries[at].folder;
		count++;
	}

	/* The mail of folders that are gone goes before their records. */
	batch = NULL;
	error = folders_forget_gone(line->db, folders, count);
	if (error == 0)
		error = ol_batch_new(&batch);
	if (error == 0)
		error = mb_folders_put(line->db, batch, folders, count);

	/* What can be done is written when the table tells something else. */
	can = 0U;
	if (error == 0) {
		error = mb_can_read(line->db, &can);
		if (error == EINVAL) {
			can = 0U;
			error = 0;
		}
	}
	if (error == 0 && can != MG_CAN)
		error = mb_can_put(batch, MG_CAN);

	/* The ids of the parts are written when they were asked for. */
	if (error == 0 && fresh) {
		now = mail_line_now(line);
		error = roles_save(batch, now, roles);
	}
	if (error == 0)
		error = ol_db_commit(line->db, batch);

	ol_batch_free(batch);
	free(folders);
	return error;
}

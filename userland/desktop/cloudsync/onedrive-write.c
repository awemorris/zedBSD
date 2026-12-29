/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Microsoft Graph OneDrive writing callbacks: create a folder or a file,
 * replace a file's bytes, rename or move, and bin an item.
 *
 * A file of any size but zero goes through an upload session in fragments, and
 * the session is kept so that an interrupted upload goes on from where the
 * service stands.  No fragment can be taken back, so the remote state is checked
 * again just before the last one, and replacing and deleting carry the entity
 * tag the engine looked at.  An item is never deleted permanently: a delete
 * leaves it in the service's recycle bin.
 */

#include "userland/desktop/cloudsync/onedrive.h"
#include "userland/desktop/cloudsync/onedrive-internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/cloudsync/upload.h"
#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/session.h"

/* The service takes fragments that are a multiple of 327,680 bytes, under 60 MiB. */
#define ONEDRIVE_FRAGMENT	8192000ULL
#define ONEDRIVE_SAVE_STEP	(32ULL * 1024ULL * 1024ULL)
#define ONEDRIVE_SESSIONS_MAX	3U
#define ONEDRIVE_STALLS_MAX	3U

/* What the fragment loop left: a settled outcome, or a session that is gone. */
#define ONEDRIVE_SETTLED	0
#define ONEDRIVE_SESSION_GONE	1

/* What the service says when asked where an upload stands. */
#define ONEDRIVE_AT		0
#define ONEDRIVE_GONE		1
#define ONEDRIVE_NOT_TOLD	2

/*
 * One file being sent, either new (parent and name) or replacing (id and seen).
 */
struct onedrive_upload {
	struct cl_onedrive *od;
	struct cl_line *line;
	struct cl_send *send;
	const char *parent;
	const char *name;
	const char *id;
	const struct cl_item *seen;
	struct cl_upload state;
	char *identity;
	uint64_t saved_at;
};

static void onedrive_request(struct cl_line *line, struct ol_call *call, int item_scoped, struct ol_outcome *outcome);
static void onedrive_settle(struct ol_outcome *outcome, unsigned kind, const char *word);
static void onedrive_words(struct ol_outcome *outcome);
static int onedrive_item_url(const struct cl_onedrive *od, const char *id, const char *tail, char *url, size_t room);
static int onedrive_child_url(const struct cl_onedrive *od, const char *parent, const char *name, const char *tail, char *url, size_t room);
static int onedrive_add_time(struct mj_value *object, int64_t modified);
static int onedrive_add_object(struct mj_value *object, const char *key, struct mj_value **child);
static int onedrive_reply_item(struct cl_onedrive *od, const struct ol_outcome *outcome, char id[1025], struct cl_item *item);
static int onedrive_next_range(const struct ol_outcome *outcome, uint64_t size, uint64_t *next, int64_t *until);
static void onedrive_make_folder(struct cl_onedrive *od, struct cl_line *line, const struct cl_edit *edit, char id[1025], struct cl_item *item, struct ol_outcome *outcome);
static void onedrive_send_file(struct onedrive_upload *upload, char *new_id, struct cl_item *item, struct ol_outcome *outcome);
static void onedrive_run_sessions(struct onedrive_upload *upload, char *new_id, struct cl_item *item, struct ol_outcome *outcome);
static void onedrive_send_empty(struct onedrive_upload *upload, char *new_id, struct cl_item *item, struct ol_outcome *outcome);
static void onedrive_open_session(struct onedrive_upload *upload, struct ol_outcome *outcome);
static int onedrive_position(struct onedrive_upload *upload, uint64_t *next, struct ol_outcome *outcome);
static void onedrive_cancel_session(struct onedrive_upload *upload);
static int onedrive_send_fragments(struct onedrive_upload *upload, uint64_t next, char *new_id, struct cl_item *item, struct ol_outcome *outcome);
static int onedrive_find_finished(struct onedrive_upload *upload, char *new_id, struct cl_item *item, struct ol_outcome *outcome);
static void onedrive_finished(struct onedrive_upload *upload, char *new_id, struct cl_item *item, struct ol_outcome *outcome);
static void onedrive_delete(struct cl_onedrive *od, struct cl_line *line, const char *id, const char *etag, struct ol_outcome *outcome);

/*
 * Vtable callback: creates a folder or a new file under a parent.
 *
 * A name already taken is OL_CONFLICT "exists"; a parent that is not there is
 * OL_REFUSED "gone".
 */
void
cl_onedrive_make(
	void *remote,
	struct cl_line *line,
	const struct cl_edit *edit,
	struct cl_send *send,
	char id[1025],
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct onedrive_upload upload;
	const char *refused;

	ol_outcome_clear(outcome);
	outcome->kind = OL_FAILED;
	id[0] = '\0';
	if (edit->name == NULL || edit->parent == NULL || edit->parent[0] == '\0')
		return;

	/* A name the service cannot hold is not sent. */
	refused = cl_name_refused(CL_NAMES_ONEDRIVE, edit->name);
	if (refused != NULL) {
		onedrive_settle(outcome, OL_REFUSED, refused);
		return;
	}

	/* A folder is one request; a file goes through the upload steps. */
	if (edit->folder != 0) {
		onedrive_make_folder(remote, line, edit, id, item, outcome);
	} else {
		memset(&upload, 0, sizeof(upload));
		upload.od = remote;
		upload.line = line;
		upload.send = send;
		upload.parent = edit->parent;
		upload.name = edit->name;
		onedrive_send_file(&upload, id, item, outcome);
	}

	onedrive_words(outcome);
}

/*
 * Vtable callback: replaces the bytes of an existing file.
 *
 * The request is bound to the entity tag in seen, so a file that changed at the
 * service is OL_CONFLICT and keeps its bytes.
 */
void
cl_onedrive_content(
	void *remote,
	struct cl_line *line,
	const char *id,
	const struct cl_item *seen,
	struct cl_send *send,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct onedrive_upload upload;

	ol_outcome_clear(outcome);
	outcome->kind = OL_FAILED;
	if (id == NULL || seen == NULL)
		return;

	memset(&upload, 0, sizeof(upload));
	upload.od = remote;
	upload.line = line;
	upload.send = send;
	upload.id = id;
	upload.seen = seen;
	onedrive_send_file(&upload, NULL, item, outcome);

	onedrive_words(outcome);
}

/*
 * Vtable callback: renames, moves or re-dates one item, sending only what
 * differs from seen.
 */
void
cl_onedrive_change(
	void *remote,
	struct cl_line *line,
	const char *id,
	const struct cl_item *seen,
	const struct cl_edit *edit,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct cl_onedrive *od;
	const struct cl_remote *self;
	struct ol_header headers[1];
	struct ol_call call;
	struct mj_value *root;
	struct mj_value *reference;
	char url[OL_HTTP_URL_MAX + 1U];
	char found_id[1025];
	struct cl_item current;
	const char *refused;
	char *body;
	size_t length;
	int rename;
	int move;
	int touch;
	int error;

	od = remote;
	self = cl_onedrive_remote();
	ol_outcome_clear(outcome);
	outcome->kind = OL_FAILED;
	if (id == NULL || seen == NULL || edit == NULL)
		return;

	/* Finds what differs; a change with nothing left to say reads the item. */
	rename = edit->name != NULL && (seen->name == NULL || strcmp(edit->name, seen->name) != 0);
	move = edit->parent != NULL && (seen->parent == NULL || strcmp(edit->parent, seen->parent) != 0);
	touch = edit->modified >= 0 && edit->modified != seen->modified;
	if (rename == 0 && move == 0 && touch == 0) {
		self->item(remote, line, id, item, outcome);
		return;
	}

	/* A name the service cannot hold is not sent. */
	if (rename != 0) {
		refused = cl_name_refused(CL_NAMES_ONEDRIVE, edit->name);
		if (refused != NULL) {
			onedrive_settle(outcome, OL_REFUSED, refused);
			return;
		}
	}

	/* Builds a body with only the changed fields. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return;
	error = 0;
	if (rename != 0)
		error = ol_json_set_text(root, "name", edit->name);
	if (error == 0 && move != 0) {
		error = onedrive_add_object(root, "parentReference", &reference);
		if (error == 0)
			error = ol_json_set_text(reference, "id", edit->parent);
	}
	if (error == 0 && touch != 0)
		error = onedrive_add_time(root, edit->modified);
	body = NULL;
	length = 0U;
	if (error == 0)
		error = ol_json_write(root, &body, &length);
	mj_free(root);
	if (error != 0)
		return;
	error = onedrive_item_url(od, id, "", url, sizeof(url));
	if (error != 0) {
		free(body);
		return;
	}

	headers[0].name = "Content-Type";
	headers[0].value = "application/json";
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "PATCH";
	call.request.url = url;
	call.request.headers = headers;
	call.request.header_count = 1U;
	call.request.body = body;
	call.request.body_length = length;
	call.flags = OL_CALL_WRITE;
	call.cost = 1U;
	onedrive_request(line, &call, 1, outcome);
	free(body);

	/* The reply is the changed item. */
	if (outcome->kind == OL_DONE) {
		error = onedrive_reply_item(od, outcome, found_id, item);
		if (error != 0)
			onedrive_settle(outcome, OL_BROKEN, "");
		else
			ol_reply_clear(&outcome->reply);
		return;
	}

	/* A move says 404 both for a missing item and for a missing new parent. */
	if (outcome->kind == OL_MISSING && move != 0) {
		memset(&current, 0, sizeof(current));
		ol_outcome_clear(outcome);
		self->item(remote, line, id, &current, outcome);
		cl_item_clear(&current);
		if (outcome->kind == OL_DONE)
			onedrive_settle(outcome, OL_REFUSED, "gone");
		return;
	}

	onedrive_words(outcome);
}

/*
 * Vtable callback: moves one item into the service's recycle bin.
 *
 * A file is deleted only at the entity tag the engine looked at.  When the tag
 * moved but the bytes did not, one more try is made with the new tag.
 */
void
cl_onedrive_bin(
	void *remote,
	struct cl_line *line,
	const char *id,
	const struct cl_item *seen,
	struct ol_outcome *outcome)
{
	struct cl_onedrive *od;
	const struct cl_remote *self;
	struct cl_item current;
	int folder;
	int unchanged;

	od = remote;
	self = cl_onedrive_remote();
	ol_outcome_clear(outcome);
	outcome->kind = OL_FAILED;
	if (id == NULL || seen == NULL)
		return;

	/* Without the tag there is no way to tell that a file is still the one seen. */
	folder = seen->kind == (unsigned)CL_FOLDER;
	if (folder == 0 && (seen->etag == NULL || seen->etag[0] == '\0')) {
		onedrive_settle(outcome, OL_BROKEN, "");
		return;
	}

	onedrive_delete(od, line, id, folder != 0 ? NULL : seen->etag, outcome);
	if (outcome->kind != OL_CONFLICT || outcome->status != 412 || folder != 0) {
		onedrive_words(outcome);
		return;
	}

	/* The tag moved: only a change that left the bytes alone lets it go. */
	memset(&current, 0, sizeof(current));
	ol_outcome_clear(outcome);
	self->item(remote, line, id, &current, outcome);
	if (outcome->kind != OL_DONE) {
		cl_item_clear(&current);
		onedrive_words(outcome);
		return;
	}
	unchanged = seen->version != NULL &&
		    cl_item_same(&current, seen->version) != 0 &&
		    current.size == seen->size &&
		    current.etag != NULL;
	if (unchanged == 0) {
		cl_item_clear(&current);
		onedrive_settle(outcome, OL_CONFLICT, "conflict");
		return;
	}
	onedrive_delete(od, line, id, current.etag, outcome);
	cl_item_clear(&current);
	onedrive_words(outcome);
}

/* Sends one call, releasing what the previous call left in outcome. */
static void
onedrive_request(
	struct cl_line *line,
	struct ol_call *call,
	int item_scoped,
	struct ol_outcome *outcome)
{
	ol_outcome_clear(outcome);
	cl_onedrive_call(line, call, item_scoped, outcome);
}

/* Replaces outcome with a verdict made here rather than by the service. */
static void
onedrive_settle(
	struct ol_outcome *outcome,
	unsigned kind,
	const char *word)
{
	ol_outcome_clear(outcome);
	outcome->kind = kind;
	(void)snprintf(outcome->word, sizeof(outcome->word), "%s", word);
}

/* Gives the refusals and precondition failures the words the user sees. */
static void
onedrive_words(
	struct ol_outcome *outcome)
{
	static const char *const known[] = {
		"name", "large", "read_only", "locked", "gone", "refused", "long", "full"
	};
	const char *word;
	size_t index;

	/* A failed precondition is a plain conflict. */
	if (outcome->kind == OL_CONFLICT && outcome->status == 412) {
		(void)snprintf(outcome->word, sizeof(outcome->word), "conflict");
		return;
	}
	if (outcome->kind != OL_REFUSED)
		return;

	/* Keeps a word that is already one of ours. */
	for (index = 0U; index < sizeof(known) / sizeof(known[0]); index++) {
		if (strcmp(outcome->word, known[index]) == 0)
			return;
	}
	word = outcome->status == 413 ? "large" : "refused";
	(void)snprintf(outcome->word, sizeof(outcome->word), "%s", word);
}

/* Formats the URL of an item, followed by tail. */
static int
onedrive_item_url(
	const struct cl_onedrive *od,
	const char *id,
	const char *tail,
	char *url,
	size_t room)
{
	char encoded[OL_HTTP_URL_MAX];
	char suffix[OL_HTTP_URL_MAX];
	int written;
	int error;

	error = cl_onedrive_encode_component(id, encoded, sizeof(encoded), 1);
	if (error != 0)
		return error;
	written = snprintf(suffix, sizeof(suffix), "/me/drive/items/%s%s", encoded, tail);
	if (written < 0 || (size_t)written >= sizeof(suffix))
		return EMSGSIZE;
	error = cl_onedrive_format_url(od, suffix, url, room);
	if (error != 0)
		return error;

	/* Succeeded: url names the item. */
	return 0;
}

/* Formats the URL of the child called name under parent, followed by tail. */
static int
onedrive_child_url(
	const struct cl_onedrive *od,
	const char *parent,
	const char *name,
	const char *tail,
	char *url,
	size_t room)
{
	char encoded_parent[OL_HTTP_URL_MAX];
	char encoded_name[OL_HTTP_URL_MAX];
	char suffix[OL_HTTP_URL_MAX];
	int written;
	int error;

	error = cl_onedrive_encode_component(parent, encoded_parent, sizeof(encoded_parent), 1);
	if (error != 0)
		return error;
	error = cl_onedrive_encode_component(name, encoded_name, sizeof(encoded_name), 0);
	if (error != 0)
		return error;
	written = snprintf(suffix, sizeof(suffix), "/me/drive/items/%s:/%s:/%s", encoded_parent, encoded_name, tail);
	if (written < 0 || (size_t)written >= sizeof(suffix))
		return EMSGSIZE;
	error = cl_onedrive_format_url(od, suffix, url, room);
	if (error != 0)
		return error;

	/* Succeeded: url names the child. */
	return 0;
}

/* Adds an empty object member and hands it back. */
static int
onedrive_add_object(
	struct mj_value *object,
	const char *key,
	struct mj_value **child)
{
	struct mj_value *value;
	int error;

	value = mj_new(MJ_OBJECT);
	if (value == NULL)
		return ENOMEM;
	error = mj_attach(object, key, value);
	if (error != 0) {
		mj_free(value);
		return ENOMEM;
	}
	*child = value;

	/* Succeeded: child belongs to object. */
	return 0;
}

/* Adds fileSystemInfo with the file's own modification time. */
static int
onedrive_add_time(
	struct mj_value *object,
	int64_t modified)
{
	struct mj_value *info;
	struct tm broken;
	struct tm *converted;
	time_t seconds;
	char text[32];
	size_t length;
	int error;

	seconds = (time_t)modified;
	converted = gmtime_r(&seconds, &broken);
	if (converted == NULL)
		return EOVERFLOW;
	length = strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &broken);
	if (length == 0U)
		return EOVERFLOW;
	error = onedrive_add_object(object, "fileSystemInfo", &info);
	if (error != 0)
		return error;
	error = ol_json_set_text(info, "lastModifiedDateTime", text);
	if (error != 0)
		return error;

	/* Succeeded: object carries the file's time. */
	return 0;
}

/* Parses a reply body that is one live driveItem. */
static int
onedrive_reply_item(
	struct cl_onedrive *od,
	const struct ol_outcome *outcome,
	char id[1025],
	struct cl_item *item)
{
	struct mj_value *root;
	int is_root;
	int is_deleted;
	int invalid;
	int error;

	if (outcome->reply.body == NULL)
		return EPROTO;
	root = NULL;
	error = ol_json_parse(outcome->reply.body, outcome->reply.length, &root);
	if (error != 0)
		return EPROTO;
	error = cl_onedrive_parse_item(od, root, id, item, NULL, &is_root, &is_deleted, &invalid);
	mj_free(root);
	if (error != 0)
		return error;
	if (is_root != 0 || is_deleted != 0 || invalid != 0)
		return EPROTO;

	/* Succeeded: item holds the reply's metadata. */
	return 0;
}

/* Reads the first nextExpectedRanges offset and the session's expiry. */
static int
onedrive_next_range(
	const struct ol_outcome *outcome,
	uint64_t size,
	uint64_t *next,
	int64_t *until)
{
	struct mj_value *root;
	struct mj_value *ranges;
	const char *text;
	char *end;
	unsigned long long offset;
	int64_t seconds;
	int nanoseconds;
	int error;

	if (outcome->reply.body == NULL)
		return EPROTO;
	root = NULL;
	error = ol_json_parse(outcome->reply.body, outcome->reply.length, &root);
	if (error != 0)
		return EPROTO;

	/* The first range names the first byte the service still wants. */
	ranges = ol_json_array(root, "nextExpectedRanges");
	if (ranges == NULL || ranges->child == NULL || ranges->child->type != MJ_STRING ||
	    ranges->child->text == NULL) {
		mj_free(root);
		return EPROTO;
	}
	text = ranges->child->text;
	errno = 0;
	offset = strtoull(text, &end, 10);
	if (errno != 0 || end == text || *end != '-' || offset > size) {
		mj_free(root);
		return EPROTO;
	}

	/* Keeps the newer expiry when the service gives one. */
	text = ol_json_text(root, "expirationDateTime");
	if (text != NULL) {
		error = ol_json_time(text, &seconds, &nanoseconds);
		if (error == 0)
			*until = seconds;
	}
	mj_free(root);
	*next = offset;

	/* Succeeded: next is the offset to send from. */
	return 0;
}

/* Creates a folder with conflictBehavior fail. */
static void
onedrive_make_folder(
	struct cl_onedrive *od,
	struct cl_line *line,
	const struct cl_edit *edit,
	char id[1025],
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct ol_header headers[1];
	struct ol_call call;
	struct mj_value *root;
	struct mj_value *facet;
	char url[OL_HTTP_URL_MAX + 1U];
	char *body;
	size_t length;
	int error;

	/* Builds the body naming the folder facet. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return;
	error = ol_json_set_text(root, "name", edit->name);
	if (error == 0)
		error = onedrive_add_object(root, "folder", &facet);
	if (error == 0)
		error = ol_json_set_text(root, "@microsoft.graph.conflictBehavior", "fail");
	body = NULL;
	length = 0U;
	if (error == 0)
		error = ol_json_write(root, &body, &length);
	mj_free(root);
	if (error != 0)
		return;
	error = onedrive_item_url(od, edit->parent, "/children", url, sizeof(url));
	if (error != 0) {
		free(body);
		return;
	}

	headers[0].name = "Content-Type";
	headers[0].value = "application/json";
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "POST";
	call.request.url = url;
	call.request.headers = headers;
	call.request.header_count = 1U;
	call.request.body = body;
	call.request.body_length = length;
	call.flags = OL_CALL_WRITE;
	call.cost = 1U;
	onedrive_request(line, &call, 1, outcome);
	free(body);

	/* A 404 names the parent, which is all this request looks up. */
	if (outcome->kind == OL_MISSING) {
		onedrive_settle(outcome, OL_REFUSED, "gone");
		return;
	}
	if (outcome->kind != OL_DONE)
		return;

	/* The folder exists: a reply that cannot be read leaves it unconfirmed. */
	error = onedrive_reply_item(od, outcome, id, item);
	if (error != 0)
		onedrive_settle(outcome, OL_UNKNOWN, "");
	else
		ol_reply_clear(&outcome->reply);
}

/* Sends a file's bytes, resuming the saved session when there is one. */
static void
onedrive_send_file(
	struct onedrive_upload *upload,
	char *new_id,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	const char *parts[3];
	int error;

	/* An empty file cannot go through a session. */
	if (upload->send->size == 0U) {
		onedrive_send_empty(upload, new_id, item, outcome);
		return;
	}

	/* Names what this upload is for, so only its own session is resumed. */
	parts[0] = upload->id == NULL ? "make" : "content";
	parts[1] = upload->id == NULL ? upload->parent : upload->id;
	parts[2] = upload->id == NULL ? upload->name : upload->seen->etag;
	error = cl_upload_identity(upload->send, parts, 3U, &upload->identity);
	if (error != 0) {
		onedrive_settle(outcome, OL_FAILED, "");
		return;
	}

	onedrive_run_sessions(upload, new_id, item, outcome);

	/* The session URL never leaves in a message or a reply body. */
	cl_upload_hide(upload->state.url, outcome);
	ol_reply_clear(&outcome->reply);
	cl_upload_clear(&upload->state);
	free(upload->identity);
	upload->identity = NULL;
}

/* Continues the saved session and opens new ones until the outcome is settled. */
static void
onedrive_run_sessions(
	struct onedrive_upload *upload,
	char *new_id,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	uint64_t next;
	unsigned sessions;
	int position;
	int stalled;
	int usable;
	int step;
	int error;

	/* Asks an earlier session how far it got. */
	next = 0U;
	error = cl_upload_load(upload->send, upload->identity, &upload->state);
	if (error == 0) {
		usable = cl_onedrive_valid_https_url(upload->state.url, OL_HTTP_URL_MAX);
		if (usable == 0)
			cl_upload_clear(&upload->state);
	}
	if (upload->state.url != NULL) {
		position = onedrive_position(upload, &next, outcome);
		if (position == ONEDRIVE_NOT_TOLD)
			return;
		if (position == ONEDRIVE_GONE) {
			cl_upload_forget(upload->send);
			cl_upload_clear(&upload->state);
			next = 0U;
		} else if (upload->send->progress != NULL) {
			stalled = upload->send->progress(upload->send->context, next);
			if (stalled != 0) {
				onedrive_settle(outcome, OL_FAILED, "");
				return;
			}
		}
		upload->saved_at = next;
	}

	/* Sends fragments, opening a new session when the old one is gone. */
	for (sessions = 0U;;) {
		if (upload->state.url == NULL) {
			if (sessions >= ONEDRIVE_SESSIONS_MAX) {
				onedrive_settle(outcome, OL_UNKNOWN, "");
				return;
			}
			sessions++;
			onedrive_open_session(upload, outcome);
			if (outcome->kind != OL_DONE)
				return;
			next = 0U;
		}
		step = onedrive_send_fragments(upload, next, new_id, item, outcome);
		if (step == ONEDRIVE_SETTLED)
			return;
		cl_upload_forget(upload->send);
		cl_upload_clear(&upload->state);
		next = 0U;
	}
}

/* Sends a file of no bytes with a single request. */
static void
onedrive_send_empty(
	struct onedrive_upload *upload,
	char *new_id,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct ol_header headers[2];
	struct ol_call call;
	char url[OL_HTTP_URL_MAX + 1U];
	size_t header_count;
	int error;

	headers[0].name = "Content-Type";
	headers[0].value = "application/octet-stream";
	header_count = 1U;

	/* Replacing checks the remote state first and stays bound to the tag seen. */
	if (upload->id != NULL) {
		if (upload->seen->etag == NULL || upload->seen->etag[0] == '\0') {
			onedrive_settle(outcome, OL_BROKEN, "");
			return;
		}
		if (upload->send->last != NULL) {
			error = upload->send->last(upload->send->context);
			if (error == ESTALE) {
				onedrive_settle(outcome, OL_CONFLICT, "conflict");
				return;
			}
			if (error != 0) {
				onedrive_settle(outcome, OL_FAILED, "");
				return;
			}
		}
		headers[1].name = "If-Match";
		headers[1].value = upload->seen->etag;
		header_count = 2U;
		error = onedrive_item_url(upload->od, upload->id, "/content", url, sizeof(url));
	} else {
		error = onedrive_child_url(upload->od, upload->parent, upload->name,
					   "content?@microsoft.graph.conflictBehavior=fail", url, sizeof(url));
	}
	if (error != 0) {
		onedrive_settle(outcome, OL_FAILED, "");
		return;
	}

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "PUT";
	call.request.url = url;
	call.request.headers = headers;
	call.request.header_count = header_count;
	call.request.body = "";
	call.request.body_length = 0U;
	call.flags = OL_CALL_WRITE;
	call.cost = 1U;
	onedrive_request(upload->line, &call, 1, outcome);

	if (outcome->kind == OL_MISSING && upload->id == NULL) {
		onedrive_settle(outcome, OL_REFUSED, "gone");
		return;
	}
	if (outcome->kind == OL_DONE)
		onedrive_finished(upload, new_id, item, outcome);
}

/* Opens an upload session and saves it before any byte is sent. */
static void
onedrive_open_session(
	struct onedrive_upload *upload,
	struct ol_outcome *outcome)
{
	struct ol_header headers[2];
	struct ol_call call;
	struct mj_value *root;
	struct mj_value *properties;
	char url[OL_HTTP_URL_MAX + 1U];
	const char *behavior;
	const char *text;
	char *body;
	size_t length;
	size_t header_count;
	int64_t seconds;
	int nanoseconds;
	unsigned attempt;
	int with_time;
	int usable;
	int error;

	headers[0].name = "Content-Type";
	headers[0].value = "application/json";
	header_count = 1U;
	behavior = "fail";
	if (upload->id != NULL) {
		if (upload->seen->etag == NULL || upload->seen->etag[0] == '\0') {
			onedrive_settle(outcome, OL_BROKEN, "");
			return;
		}
		headers[1].name = "If-Match";
		headers[1].value = upload->seen->etag;
		header_count = 2U;
		behavior = "replace";
		error = onedrive_item_url(upload->od, upload->id, "/createUploadSession", url, sizeof(url));
	} else {
		error = onedrive_child_url(upload->od, upload->parent, upload->name, "createUploadSession", url, sizeof(url));
	}
	if (error != 0) {
		onedrive_settle(outcome, OL_FAILED, "");
		return;
	}

	/* A service that refuses the file time is asked once more without it. */
	for (attempt = 0U; attempt < 2U; attempt++) {
		with_time = attempt == 0U && upload->send->modified >= 0;
		root = mj_new(MJ_OBJECT);
		if (root == NULL) {
			onedrive_settle(outcome, OL_FAILED, "");
			return;
		}
		error = onedrive_add_object(root, "item", &properties);
		if (error == 0)
			error = ol_json_set_text(properties, "@microsoft.graph.conflictBehavior", behavior);
		if (error == 0 && upload->id == NULL)
			error = ol_json_set_text(properties, "name", upload->name);
		if (error == 0 && with_time != 0)
			error = onedrive_add_time(properties, upload->send->modified);
		body = NULL;
		length = 0U;
		if (error == 0)
			error = ol_json_write(root, &body, &length);
		mj_free(root);
		if (error != 0) {
			onedrive_settle(outcome, OL_FAILED, "");
			return;
		}

		memset(&call, 0, sizeof(call));
		ol_request_init(&call.request);
		call.request.method = "POST";
		call.request.url = url;
		call.request.headers = headers;
		call.request.header_count = header_count;
		call.request.body = body;
		call.request.body_length = length;
		call.flags = OL_CALL_WRITE;
		call.cost = 1U;
		onedrive_request(upload->line, &call, 1, outcome);
		free(body);
		if (outcome->status != 400 || with_time == 0)
			break;
	}

	if (outcome->kind == OL_MISSING && upload->id == NULL) {
		onedrive_settle(outcome, OL_REFUSED, "gone");
		return;
	}
	if (outcome->kind != OL_DONE)
		return;

	/* Takes the session URL, which must be HTTPS, and its expiry. */
	if (outcome->reply.body == NULL) {
		onedrive_settle(outcome, OL_BROKEN, "");
		return;
	}
	root = NULL;
	error = ol_json_parse(outcome->reply.body, outcome->reply.length, &root);
	if (error != 0) {
		onedrive_settle(outcome, OL_BROKEN, "");
		return;
	}
	text = ol_json_text(root, "uploadUrl");
	usable = 0;
	if (text != NULL)
		usable = cl_onedrive_valid_https_url(text, OL_HTTP_URL_MAX);
	if (usable == 0) {
		mj_free(root);
		onedrive_settle(outcome, OL_BROKEN, "");
		return;
	}
	upload->state.url = strdup(text);
	upload->state.until = 0;
	text = ol_json_text(root, "expirationDateTime");
	if (text != NULL) {
		error = ol_json_time(text, &seconds, &nanoseconds);
		if (error == 0)
			upload->state.until = seconds;
	}
	mj_free(root);
	ol_reply_clear(&outcome->reply);
	if (upload->state.url == NULL) {
		onedrive_settle(outcome, OL_FAILED, "");
		return;
	}

	/* A session that cannot be remembered is given up before anything is sent. */
	error = cl_upload_save(upload->send, upload->identity, &upload->state, 0U);
	if (error != 0) {
		onedrive_cancel_session(upload);
		onedrive_settle(outcome, OL_FAILED, "");
		return;
	}
	upload->saved_at = 0U;
}

/* Asks the session where it stands. */
static int
onedrive_position(
	struct onedrive_upload *upload,
	uint64_t *next,
	struct ol_outcome *outcome)
{
	struct ol_call call;
	int error;

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = upload->state.url;
	call.flags = OL_CALL_PLAIN;
	call.cost = 1U;
	onedrive_request(upload->line, &call, 0, outcome);

	if (outcome->kind == OL_MISSING || outcome->kind == OL_MARK_GONE)
		return ONEDRIVE_GONE;
	if (outcome->kind != OL_DONE)
		return ONEDRIVE_NOT_TOLD;

	error = onedrive_next_range(outcome, upload->send->size, next, &upload->state.until);
	if (error != 0) {
		onedrive_settle(outcome, OL_BROKEN, "");
		return ONEDRIVE_NOT_TOLD;
	}

	/* The session is open and wants bytes from next. */
	return ONEDRIVE_AT;
}

/* Asks the service to drop a session; the outcome does not matter. */
static void
onedrive_cancel_session(
	struct onedrive_upload *upload)
{
	struct ol_call call;
	struct ol_outcome ignored;

	memset(&ignored, 0, sizeof(ignored));
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "DELETE";
	call.request.url = upload->state.url;
	call.flags = OL_CALL_PLAIN | OL_CALL_WRITE;
	call.cost = 1U;
	onedrive_request(upload->line, &call, 0, &ignored);
	ol_outcome_clear(&ignored);
}

/* Sends the fragments from next until the outcome is settled or the session is gone. */
static int
onedrive_send_fragments(
	struct onedrive_upload *upload,
	uint64_t next,
	char *new_id,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct cl_send *send;
	struct ol_header headers[1];
	struct ol_call call;
	struct ol_outcome asked;
	char range[96];
	uint64_t length;
	uint64_t told;
	unsigned stalls;
	int last;
	int position;
	int stalled;
	int finished;
	int error;

	/* Each pass sends one fragment and follows what the service answers. */
	send = upload->send;
	for (stalls = 0U;;) {
		/* A session that has every byte but gave no item is looked up. */
		if (next >= send->size) {
			finished = onedrive_find_finished(upload, new_id, item, outcome);
			if (finished != 0)
				return ONEDRIVE_SETTLED;
			return ONEDRIVE_SESSION_GONE;
		}

		length = send->size - next;
		if (length > ONEDRIVE_FRAGMENT)
			length = ONEDRIVE_FRAGMENT;
		last = next + length == send->size;

		/* Looks at the remote state once more before the file comes into being. */
		if (last != 0 && send->last != NULL) {
			error = send->last(send->context);
			if (error == ESTALE) {
				onedrive_cancel_session(upload);
				cl_upload_forget(send);
				onedrive_settle(outcome, OL_CONFLICT, "conflict");
				return ONEDRIVE_SETTLED;
			}
			if (error != 0) {
				onedrive_settle(outcome, OL_FAILED, "");
				return ONEDRIVE_SETTLED;
			}
		}

		(void)snprintf(range, sizeof(range), "bytes %llu-%llu/%llu",
			       (unsigned long long)next,
			       (unsigned long long)(next + length - 1U),
			       (unsigned long long)send->size);
		headers[0].name = "Content-Range";
		headers[0].value = range;
		memset(&call, 0, sizeof(call));
		ol_request_init(&call.request);
		call.request.method = "PUT";
		call.request.url = upload->state.url;
		call.request.headers = headers;
		call.request.header_count = 1U;
		call.request.body_file = send->source;
		call.request.body_offset = (int64_t)next;
		call.request.body_file_length = (int64_t)length;
		call.flags = OL_CALL_PLAIN | OL_CALL_WRITE;
		call.cost = 1U;
		onedrive_request(upload->line, &call, 0, outcome);

		if (outcome->kind == OL_DONE) {
			/* 201 or 200 ends the session with the item. */
			if (outcome->status == 200 || outcome->status == 201) {
				onedrive_finished(upload, new_id, item, outcome);
				cl_upload_forget(send);
				return ONEDRIVE_SETTLED;
			}

			error = onedrive_next_range(outcome, send->size, &told, &upload->state.until);
			if (outcome->status != 202 || error != 0) {
				onedrive_settle(outcome, OL_BROKEN, "");
				return ONEDRIVE_SETTLED;
			}

			/* A service that never moves on is not fed forever. */
			if (told <= next) {
				stalls++;
				if (stalls >= ONEDRIVE_STALLS_MAX) {
					onedrive_settle(outcome, OL_UNKNOWN, "");
					return ONEDRIVE_SETTLED;
				}
			} else {
				stalls = 0U;
			}
			next = told;
			if (send->progress != NULL) {
				stalled = send->progress(send->context, next);
				if (stalled != 0) {
					onedrive_settle(outcome, OL_FAILED, "");
					return ONEDRIVE_SETTLED;
				}
			}

			/* A state that cannot be saved again still names the session. */
			if (next >= upload->saved_at + ONEDRIVE_SAVE_STEP) {
				(void)cl_upload_save(send, upload->identity, &upload->state, next);
				upload->saved_at = next;
			}
			continue;
		}

		/* A name taken or a tag that moved ends this session for good. */
		if (outcome->kind == OL_CONFLICT) {
			cl_upload_forget(send);
			return ONEDRIVE_SETTLED;
		}

		/* A session that is gone may have finished first. */
		if (outcome->kind == OL_MISSING || outcome->kind == OL_MARK_GONE) {
			finished = 0;
			if (last != 0)
				finished = onedrive_find_finished(upload, new_id, item, outcome);
			if (finished != 0)
				return ONEDRIVE_SETTLED;
			return ONEDRIVE_SESSION_GONE;
		}

		/* A lost reply or a range already taken: the session says where it stands. */
		if (outcome->kind == OL_UNKNOWN || outcome->kind == OL_SERVER ||
		    outcome->kind == OL_OFFLINE || outcome->status == 416) {
			stalls++;
			if (stalls >= ONEDRIVE_STALLS_MAX) {
				if (outcome->status == 416)
					onedrive_settle(outcome, OL_UNKNOWN, "");
				return ONEDRIVE_SETTLED;
			}
			memset(&asked, 0, sizeof(asked));
			position = onedrive_position(upload, &told, &asked);
			if (position == ONEDRIVE_AT) {
				ol_outcome_clear(&asked);
				next = told;
				if (send->progress != NULL) {
					stalled = send->progress(send->context, next);
					if (stalled != 0) {
						onedrive_settle(outcome, OL_FAILED, "");
						return ONEDRIVE_SETTLED;
					}
				}
				continue;
			}
			if (position == ONEDRIVE_GONE) {
				ol_outcome_clear(&asked);
				finished = 0;
				if (last != 0)
					finished = onedrive_find_finished(upload, new_id, item, outcome);
				if (finished != 0)
					return ONEDRIVE_SETTLED;
				return ONEDRIVE_SESSION_GONE;
			}

			/* Keeps the first answer, except that a range refusal says nothing. */
			if (outcome->status == 416) {
				ol_outcome_clear(outcome);
				*outcome = asked;
				memset(&asked, 0, sizeof(asked));
			}
			ol_outcome_clear(&asked);
			return ONEDRIVE_SETTLED;
		}

		/* Any other refusal gets a fresh session next time. */
		if (outcome->kind == OL_REFUSED)
			cl_upload_forget(send);
		return ONEDRIVE_SETTLED;
	}
}

/*
 * Tells whether an upload whose session vanished at the last fragment was
 * finished.  Returns 1 with outcome settled, or 0 when nothing shows it was and
 * the bytes should be sent again.
 */
static int
onedrive_find_finished(
	struct onedrive_upload *upload,
	char *new_id,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	const struct cl_remote *self;
	struct cl_item found;
	char found_id[1025];
	int same;

	self = cl_onedrive_remote();
	memset(&found, 0, sizeof(found));
	ol_outcome_clear(outcome);

	/* A new file: a child of that name sends the engine to compare it. */
	if (upload->id == NULL) {
		self->child(upload->od, upload->line, upload->parent, upload->name, found_id, &found, outcome);
		cl_item_clear(&found);
		if (outcome->kind == OL_MISSING)
			return 0;
		if (outcome->kind == OL_DONE)
			onedrive_settle(outcome, OL_CONFLICT, "exists");
		else
			onedrive_settle(outcome, OL_UNKNOWN, "");
		return 1;
	}

	/* A replacement of the same fingerprint cannot be told apart, so send it. */
	if (upload->send->version == NULL ||
	    (upload->seen->version != NULL &&
	     strcmp(upload->send->version, upload->seen->version) == 0))
		return 0;

	self->item(upload->od, upload->line, upload->id, &found, outcome);
	if (outcome->kind == OL_MISSING) {
		cl_item_clear(&found);
		return 1;
	}
	if (outcome->kind != OL_DONE) {
		cl_item_clear(&found);
		onedrive_settle(outcome, OL_UNKNOWN, "");
		return 1;
	}
	same = cl_item_same(&found, upload->send->version) != 0 && found.size == upload->send->size;
	if (same == 0) {
		cl_item_clear(&found);
		return 0;
	}
	cl_item_clear(item);
	*item = found;
	if (new_id != NULL)
		(void)snprintf(new_id, 1025U, "%s", upload->id);

	/* The bytes are there under this file. */
	return 1;
}

/* Reads the item back after the service accepted the bytes. */
static void
onedrive_finished(
	struct onedrive_upload *upload,
	char *new_id,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	const struct cl_remote *self;
	struct cl_item told;
	char told_id[1025];
	char id[1025];
	int have_told;
	int moved;
	int error;

	self = cl_onedrive_remote();
	memset(&told, 0, sizeof(told));
	error = onedrive_reply_item(upload->od, outcome, told_id, &told);
	have_told = error == 0;
	if (upload->id != NULL) {
		(void)snprintf(id, sizeof(id), "%s", upload->id);
	} else if (have_told != 0) {
		(void)snprintf(id, sizeof(id), "%s", told_id);
	} else {
		onedrive_settle(outcome, OL_UNKNOWN, "");
		cl_item_clear(&told);
		return;
	}

	/* The reply carries only default fields, so the item is read in full. */
	ol_outcome_clear(outcome);
	self->item(upload->od, upload->line, id, item, outcome);
	if (outcome->kind != OL_DONE) {
		onedrive_settle(outcome, OL_UNKNOWN, "");
		cl_item_clear(&told);
		return;
	}

	/*
	 * A fingerprint that differs from the reply to our own write means that
	 * someone else wrote in between.  The write's own state is returned, so
	 * that theirs arrives as a change rather than passing for ours.
	 */
	moved = have_told != 0 && told.version != NULL && item->version != NULL &&
		strncmp(told.version, "q:", 2U) == 0 && strncmp(item->version, "q:", 2U) == 0 &&
		strcmp(told.version, item->version) != 0;
	if (moved != 0) {
		cl_item_clear(item);
		*item = told;
		memset(&told, 0, sizeof(told));
	}
	cl_item_clear(&told);
	if (new_id != NULL)
		(void)snprintf(new_id, 1025U, "%s", id);
	ol_reply_clear(&outcome->reply);
}

/* Sends DELETE for one item, bound to etag when one is given. */
static void
onedrive_delete(
	struct cl_onedrive *od,
	struct cl_line *line,
	const char *id,
	const char *etag,
	struct ol_outcome *outcome)
{
	struct ol_header headers[1];
	struct ol_call call;
	char url[OL_HTTP_URL_MAX + 1U];
	int error;

	error = onedrive_item_url(od, id, "", url, sizeof(url));
	if (error != 0) {
		onedrive_settle(outcome, OL_FAILED, "");
		return;
	}

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "DELETE";
	call.request.url = url;
	if (etag != NULL) {
		headers[0].name = "If-Match";
		headers[0].value = etag;
		call.request.headers = headers;
		call.request.header_count = 1U;
	}
	call.flags = OL_CALL_WRITE;
	call.cost = 1U;
	onedrive_request(line, &call, 1, outcome);
}

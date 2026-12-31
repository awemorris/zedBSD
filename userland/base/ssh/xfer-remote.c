/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests of scp and sftp answered one at a time, and the wildcards
 * of the remote side (xfer-remote.h).
 */

#include <errno.h>
#include <fnmatch.h>
#include <stdlib.h>
#include <string.h>

#include "xfer-remote.h"

/* The signals during one wait after which the wait is given up. */
#define REMOTE_GIVE_UP		2U

static int remote_match(struct xfer_link *link, const char *pattern, struct xfer_list *list, int as_glob);
static int remote_wait(struct xfer_link *link, uint32_t id, struct sftp_client_reply *reply);
static int remote_answer(struct xfer_link *link, int queued, uint32_t id, uint8_t type, struct sftp_client_reply *reply);
static int remote_take_entries(struct xfer_link *link, struct xfer_list *list);
static int remote_match_component(struct xfer_link *link, const struct xfer_list *bases, const char *component, int last, struct xfer_list *matches);
static int remote_match_directory(struct xfer_link *link, const char *directory, const char *component, struct xfer_list *matches);
static int remote_match_literal(struct xfer_link *link, const char *directory, const char *component, int last, struct xfer_list *matches);
static int remote_add_path(struct xfer_list *list, const char *directory, const char *name, size_t name_size, const struct ssh_sftp_attrs *attrs);
static int remote_is_wildcard(const char *component);
static void remote_unescape(const char *component, char *literal);
static int remote_compare(const void *first, const void *second);

/*
 * Frees the entries of a list.
 */
void
xfer_list_free(
	struct xfer_list *list)
{
	size_t index;

	/* Releases the strings of every entry, then the array. */
	for (index = 0; index < list->count; index++) {
		free(list->entries[index].name);
		free(list->entries[index].long_name);
	}

	/* Leaves the list empty and usable again. */
	free(list->entries);
	memset(list, 0, sizeof(*list));
}

/*
 * Appends one entry to a list.
 */
int
xfer_list_add(
	struct xfer_list *list,
	const uint8_t *name,
	size_t name_size,
	const uint8_t *long_name,
	size_t long_size,
	const struct ssh_sftp_attrs *attrs)
{
	struct xfer_entry *grown;
	struct xfer_entry *entry;
	size_t capacity;
	size_t room;

	/* Refuses one more entry than the limit, or names past their limit. */
	if (list->count >= XFER_LIST_ENTRIES_MAX)
		return E2BIG;

	/* Then the room the names have left. */
	room = XFER_LIST_BYTES_MAX - list->name_bytes;
	if (name_size > room || long_size > room - name_size)
		return E2BIG;

	/* Grows the array by doubling. */
	if (list->count == list->capacity) {
		capacity = list->capacity * 2U + 16U;
		grown = realloc(list->entries, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;

		/* Takes the grown array. */
		list->entries = grown;
		list->capacity = capacity;
	}

	/* Copies the two strings, each with a NUL of its own. */
	entry = &list->entries[list->count];
	memset(entry, 0, sizeof(*entry));
	entry->name = malloc(name_size + 1U);
	if (entry->name == NULL)
		return ENOMEM;

	/* And the long name. */
	entry->long_name = malloc(long_size + 1U);
	if (entry->long_name == NULL) {
		free(entry->name);
		entry->name = NULL;
		return ENOMEM;
	}

	/* Fills the entry. */
	if (name_size > 0)
		memcpy(entry->name, name, name_size);

	/* Ends the name. */
	entry->name[name_size] = '\0';
	entry->name_size = name_size;
	if (long_size > 0)
		memcpy(entry->long_name, long_name, long_size);

	/* Ends the long name. */
	entry->long_name[long_size] = '\0';
	entry->long_size = long_size;
	entry->attrs = *attrs;
	list->count++;
	list->name_bytes += name_size + long_size;

	/* Succeeded: the list holds the entry. */
	return 0;
}

/*
 * Reads the attributes of a path.
 */
int
xfer_remote_stat(
	struct xfer_link *link,
	const char *path,
	int follow,
	struct ssh_sftp_attrs *attrs)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	uint32_t id;
	size_t length;
	int queued;
	int error;

	/* Asks with STAT or LSTAT. */
	memset(attrs, 0, sizeof(*attrs));
	client = xfer_link_client(link);
	length = strlen(path);
	if (follow)
		queued = sftp_client_stat(client, (const uint8_t *)path, length, &id);
	else
		queued = sftp_client_lstat(client, (const uint8_t *)path, length, &id);

	/* Waits for the server's attributes. */
	error = remote_answer(link, queued, id, SSH_FXP_ATTRS, &reply);
	if (error != 0)
		return error;

	/* Succeeded: the server's attributes. */
	*attrs = reply.attrs;
	return 0;
}

/*
 * Makes a directory on the server.
 */
int
xfer_remote_mkdir(
	struct xfer_link *link,
	const char *path,
	uint32_t mode)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	struct ssh_sftp_attrs attrs;
	uint32_t id;
	size_t length;
	int queued;
	int error;

	/* Sends the mode with MKDIR. */
	memset(&attrs, 0, sizeof(attrs));
	attrs.flags = SSH_FILEXFER_ATTR_PERMISSIONS;
	attrs.permissions = mode;
	client = xfer_link_client(link);
	length = strlen(path);
	queued = sftp_client_mkdir(client, (const uint8_t *)path, length, &attrs, &id);
	error = remote_answer(link, queued, id, SSH_FXP_STATUS, &reply);
	if (error != 0)
		return error;

	/* Succeeded: the directory is there. */
	return 0;
}

/*
 * Sets attributes of a path.
 */
int
xfer_remote_setstat(
	struct xfer_link *link,
	const char *path,
	const struct ssh_sftp_attrs *attrs)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	uint32_t id;
	size_t length;
	int queued;
	int error;

	/* Sends SETSTAT. */
	client = xfer_link_client(link);
	length = strlen(path);
	queued = sftp_client_setstat(client, (const uint8_t *)path, length, attrs, &id);
	error = remote_answer(link, queued, id, SSH_FXP_STATUS, &reply);
	if (error != 0)
		return error;

	/* Succeeded: the attributes are set. */
	return 0;
}

/*
 * Gives the server's absolute form of a path.
 */
int
xfer_remote_realpath(
	struct xfer_link *link,
	const char *path,
	char *resolved,
	size_t capacity)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	struct ssh_sftp_attrs attrs;
	const uint8_t *name;
	const uint8_t *long_name;
	size_t name_size;
	size_t long_size;
	uint32_t id;
	size_t length;
	int queued;
	int error;

	/* Asks with REALPATH. */
	client = xfer_link_client(link);
	length = strlen(path);
	queued = sftp_client_realpath(client, (const uint8_t *)path, length, &id);
	error = remote_answer(link, queued, id, SSH_FXP_NAME, &reply);
	if (error != 0)
		return error;

	/* Takes the one name of the answer. */
	error = sftp_client_name_next(client, &name, &name_size, &long_name, &long_size, &attrs);
	if (error != 0 || name_size >= capacity)
		return EPROTO;

	/* Copies the name out. */
	memcpy(resolved, name, name_size);
	resolved[name_size] = '\0';

	/* Succeeded: resolved holds the path. */
	return 0;
}

/*
 * Opens a file on the server.
 */
int
xfer_remote_open(
	struct xfer_link *link,
	const char *path,
	uint32_t pflags,
	const struct ssh_sftp_attrs *attrs,
	uint8_t *handle,
	size_t *handle_size)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	uint32_t id;
	size_t length;
	int queued;
	int error;

	/* Sends OPEN. */
	*handle_size = 0;
	client = xfer_link_client(link);
	length = strlen(path);
	queued = sftp_client_open_file(client, (const uint8_t *)path, length, pflags, attrs, &id);
	error = remote_answer(link, queued, id, SSH_FXP_HANDLE, &reply);
	if (error != 0)
		return error;

	/* Keeps the handle, which the client has bounded. */
	memcpy(handle, reply.handle, reply.handle_size);
	*handle_size = reply.handle_size;

	/* Succeeded: the file is open. */
	return 0;
}

/*
 * Reads the attributes of an open file.
 */
int
xfer_remote_fstat(
	struct xfer_link *link,
	const uint8_t *handle,
	size_t handle_size,
	struct ssh_sftp_attrs *attrs)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	uint32_t id;
	int queued;
	int error;

	/* Sends FSTAT. */
	memset(attrs, 0, sizeof(*attrs));
	client = xfer_link_client(link);
	queued = sftp_client_fstat(client, handle, handle_size, &id);
	error = remote_answer(link, queued, id, SSH_FXP_ATTRS, &reply);
	if (error != 0)
		return error;

	/* Succeeded: the file's attributes. */
	*attrs = reply.attrs;
	return 0;
}

/*
 * Sets attributes of an open file.
 */
int
xfer_remote_fsetstat(
	struct xfer_link *link,
	const uint8_t *handle,
	size_t handle_size,
	const struct ssh_sftp_attrs *attrs)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	uint32_t id;
	int queued;
	int error;

	/* Sends FSETSTAT. */
	client = xfer_link_client(link);
	queued = sftp_client_fsetstat(client, handle, handle_size, attrs, &id);
	error = remote_answer(link, queued, id, SSH_FXP_STATUS, &reply);
	if (error != 0)
		return error;

	/* Succeeded: the attributes are set. */
	return 0;
}

/*
 * Closes a handle.
 */
int
xfer_remote_close(
	struct xfer_link *link,
	const uint8_t *handle,
	size_t handle_size)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	uint32_t id;
	int queued;
	int error;

	/* Sends CLOSE. */
	client = xfer_link_client(link);
	queued = sftp_client_close_handle(client, handle, handle_size, &id);
	error = remote_answer(link, queued, id, SSH_FXP_STATUS, &reply);
	if (error != 0)
		return error;

	/* Succeeded: the handle is closed. */
	return 0;
}

/*
 * Removes a file of the server.
 */
int
xfer_remote_remove(
	struct xfer_link *link,
	const char *path)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	uint32_t id;
	size_t length;
	int queued;
	int error;

	/* Sends REMOVE. */
	client = xfer_link_client(link);
	length = strlen(path);
	queued = sftp_client_remove(client, (const uint8_t *)path, length, &id);
	error = remote_answer(link, queued, id, SSH_FXP_STATUS, &reply);
	if (error != 0)
		return error;

	/* Succeeded: the file is gone. */
	return 0;
}

/*
 * Removes a directory of the server.
 */
int
xfer_remote_rmdir(
	struct xfer_link *link,
	const char *path)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	uint32_t id;
	size_t length;
	int queued;
	int error;

	/* Sends RMDIR. */
	client = xfer_link_client(link);
	length = strlen(path);
	queued = sftp_client_rmdir(client, (const uint8_t *)path, length, &id);
	error = remote_answer(link, queued, id, SSH_FXP_STATUS, &reply);
	if (error != 0)
		return error;

	/* Succeeded: the directory is gone. */
	return 0;
}

/*
 * Renames a path of the server.
 */
int
xfer_remote_rename(
	struct xfer_link *link,
	const char *old_path,
	const char *new_path)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	uint32_t id;
	size_t old_size;
	size_t new_size;
	int queued;
	int error;

	/* Sends RENAME. */
	old_size = strlen(old_path);
	new_size = strlen(new_path);
	client = xfer_link_client(link);
	queued = sftp_client_rename(client, (const uint8_t *)old_path, old_size, (const uint8_t *)new_path, new_size, &id);
	error = remote_answer(link, queued, id, SSH_FXP_STATUS, &reply);
	if (error != 0)
		return error;

	/* Succeeded: the new name is there. */
	return 0;
}

/*
 * Makes a symbolic link on the server.
 */
int
xfer_remote_symlink(
	struct xfer_link *link,
	const char *target,
	const char *link_path)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	uint32_t id;
	size_t target_size;
	size_t link_size;
	int queued;
	int error;

	/* Sends SYMLINK; the client puts the two in the order servers read. */
	target_size = strlen(target);
	link_size = strlen(link_path);
	client = xfer_link_client(link);
	queued = sftp_client_symlink(client, (const uint8_t *)target, target_size, (const uint8_t *)link_path, link_size, &id);
	error = remote_answer(link, queued, id, SSH_FXP_STATUS, &reply);
	if (error != 0)
		return error;

	/* Succeeded: the link is there. */
	return 0;
}

/*
 * Lists a directory of the server.
 */
int
xfer_remote_list(
	struct xfer_link *link,
	const char *path,
	struct xfer_list *list)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	uint8_t handle[XFER_HANDLE_MAX];
	size_t handle_size;
	size_t length;
	uint32_t id;
	unsigned stops;
	unsigned now;
	int queued;
	int error;
	int closed;

	/* Opens the directory. */
	stops = xfer_link_stop_requests();
	client = xfer_link_client(link);
	length = strlen(path);
	queued = sftp_client_opendir(client, (const uint8_t *)path, length, &id);
	error = remote_answer(link, queued, id, SSH_FXP_HANDLE, &reply);
	if (error != 0)
		return error;

	/* Keeps the handle, which the client has bounded. */
	handle_size = reply.handle_size;
	memcpy(handle, reply.handle, handle_size);

	/* Reads until the end, an empty answer or a failure. */
	for (;;) {
		queued = sftp_client_readdir(client, handle, handle_size, &id);
		error = remote_answer(link, queued, id, SSH_FXP_NAME, &reply);
		if (error == ENODATA) {
			error = 0;
			break;
		}

		/* A failure or an answer with no names ends the listing. */
		if (error != 0 || reply.count == 0)
			break;

		/* Keeps the entries of this answer. */
		error = remote_take_entries(link, list);
		if (error != 0)
			break;

		/* Between two answers a first signal is enough to stop. */
		now = xfer_link_stop_requests();
		if (now != stops)
			break;
	}

	/* Closes the handle unless the connection is gone. */
	if (error != EPIPE && error != EINTR) {
		closed = xfer_remote_close(link, handle, handle_size);
		if (error == 0 && closed != 0)
			error = closed;
	}

	/* A signal cut the listing short, or came as it ended. */
	now = xfer_link_stop_requests();
	if (error == 0 && now != stops)
		error = EINTR;

	/* Reports why the listing failed. */
	if (error != 0)
		return error;

	/* Succeeded: the list is complete. */
	return 0;
}

/*
 * Finds the paths a pattern names, a name there as written before the
 * pattern.
 */
int
xfer_remote_match(
	struct xfer_link *link,
	const char *pattern,
	struct xfer_list *list)
{
	int error;

	/* The name itself wins (scp). */
	error = remote_match(link, pattern, list, 0);
	if (error != 0)
		return error;

	/* Succeeded: the paths are in the list. */
	return 0;
}

/*
 * Finds the paths a pattern names as glob(3) does.
 */
int
xfer_remote_glob(
	struct xfer_link *link,
	const char *pattern,
	struct xfer_list *list)
{
	int error;

	/* A wildcard is matched even when a name is written the same (sftp). */
	error = remote_match(link, pattern, list, 1);
	if (error != 0)
		return error;

	/* Succeeded: the paths are in the list. */
	return 0;
}

/*
 * Finds the paths of a pattern; as_glob matches a pattern that has
 * wildcards or quotes without asking for a name written the same first.
 */
static int
remote_match(
	struct xfer_link *link,
	const char *pattern,
	struct xfer_list *list,
	int as_glob)
{
	struct ssh_sftp_attrs attrs;
	struct xfer_list bases;
	struct xfer_list matches;
	char component[XFER_PATH_MAX + 1U];
	const char *start;
	const char *slash;
	const char *rest;
	const char *backslash;
	size_t length;
	int wildcard;
	int quoted;
	int last;
	int error;

	/* A path that does not fit the protocol names nothing. */
	length = strlen(pattern);
	if (length > XFER_PATH_MAX)
		return ENAMETOOLONG;

	/* What the pattern holds. */
	wildcard = remote_is_wildcard(pattern);
	quoted = 0;
	backslash = strchr(pattern, '\\');
	if (backslash != NULL)
		quoted = 1;

	/* A name that is there as written is taken as it is; a plain path reports its own failure. */
	if (!as_glob ||
	    (!wildcard && !quoted)) {
		error = xfer_remote_stat(link, pattern, 0, &attrs);

		/* The name as written is the one match. */
		if (error == 0) {
			error = xfer_list_add(list, (const uint8_t *)pattern, length, NULL, 0, &attrs);
			return error;
		}

		/* A connection that ended or a signal ends the search. */
		if (error == EPIPE || error == EINTR)
			return error;

		/* A plain path reports why it was not found. */
		if (!wildcard && !quoted)
			return error;
	}

	/* Starts at the root or at the starting directory. */
	memset(&bases, 0, sizeof(bases));
	memset(&attrs, 0, sizeof(attrs));
	start = pattern;
	if (*start == '/')
		error = xfer_list_add(&bases, (const uint8_t *)"/", 1U, NULL, 0, &attrs);
	else
		error = xfer_list_add(&bases, (const uint8_t *)"", 0, NULL, 0, &attrs);

	/* Matches one component after another, against what the ones before gave. */
	while (error == 0 && *start != '\0') {
		if (*start == '/') {
			start++;
			continue;
		}

		/* Cuts the next component out of the pattern. */
		slash = strchr(start, '/');
		if (slash == NULL)
			slash = start + strlen(start);

		/* Copies the component into a string of its own. */
		memcpy(component, start, (size_t)(slash - start));
		component[slash - start] = '\0';
		rest = slash;
		while (*rest == '/')
			rest++;

		/* Notes whether it is the last one. */
		last = 0;
		if (*rest == '\0')
			last = 1;

		/* The matches of this component become the bases of the next. */
		memset(&matches, 0, sizeof(matches));
		error = remote_match_component(link, &bases, component, last, &matches);
		if (bases.refused)
			matches.refused = 1;

		/* The matches take the place of the bases. */
		xfer_list_free(&bases);
		bases = matches;
		start = rest;
	}

	/* A pattern ending in "/" names directories only. */
	if (error == 0 &&
	    length > 0 &&
	    pattern[length - 1U] == '/') {
		memset(&matches, 0, sizeof(matches));
		error = remote_match_component(link, &bases, "", 1, &matches);
		if (bases.refused)
			matches.refused = 1;

		/* The matches take the place of the bases. */
		xfer_list_free(&bases);
		bases = matches;
	}

	/* No match is the same as a name that is not there. */
	if (error == 0 && bases.count == 0)
		error = ENOENT;

	/* The failure, and whether a name was refused, go to the caller. */
	if (error != 0) {
		list->refused = bases.refused;
		xfer_list_free(&bases);
		return error;
	}

	/* Hands the sorted matches to the caller. */
	qsort(bases.entries, bases.count, sizeof(bases.entries[0]), remote_compare);
	*list = bases;

	/* Succeeded: there is at least one match. */
	return 0;
}

/*
 * Turns a status reply into an errno value.
 */
int
xfer_remote_status(
	struct xfer_link *link,
	const struct sftp_client_reply *reply)
{
	/* Only a status says how a request went. */
	if (reply->error != 0 || reply->type != SSH_FXP_STATUS)
		return EPROTO;

	/* Keeps the words for a message. */
	xfer_link_keep_status(link, reply->code, reply->message, reply->message_size);

	/* Maps the codes of the protocol. */
	switch (reply->code) {
	case SSH_FX_OK:
		return 0;
	case SSH_FX_EOF:
		return ENODATA;
	case SSH_FX_NO_SUCH_FILE:
		return ENOENT;
	case SSH_FX_PERMISSION_DENIED:
		return EACCES;
	case SSH_FX_BAD_MESSAGE:
		return EBADMSG;
	case SSH_FX_NO_CONNECTION:
	case SSH_FX_CONNECTION_LOST:
		return EPIPE;
	case SSH_FX_OP_UNSUPPORTED:
		return ENOTSUP;
	default:
		return EIO;
	}
}

/*
 * Returns the server's words for a failure.
 */
const uint8_t *
xfer_remote_detail(
	struct xfer_link *link,
	int error,
	size_t *size)
{
	const uint8_t *text;

	/* Only the general failure says nothing by itself. */
	*size = 0;
	if (link == NULL || error != EIO)
		return NULL;

	/* The words of the status kept. */
	text = xfer_link_status_text(link, size);

	/* Succeeded: the server's words, and their size. */
	return text;
}

/* Waits for the reply to the request id, past a first signal. */
static int
remote_wait(
	struct xfer_link *link,
	uint32_t id,
	struct sftp_client_reply *reply)
{
	unsigned signals;
	int error;

	/* Reads replies until the one asked for. */
	signals = 0;
	for (;;) {
		error = xfer_link_step(link, reply);
		if (error == EINTR) {
			signals++;
			if (signals >= REMOTE_GIVE_UP)
				return EINTR;

			continue;
		}

		/* A connection that ended has no answer. */
		if (error != 0)
			return error;

		/* A reply to another request is passed over. */
		if (reply->id == id)
			return 0;
	}
}

/*
 * Takes the answer of a request just queued (queued is what queueing
 * returned).  A status reply where another type was wanted is the
 * request's failure.
 */
static int
remote_answer(
	struct xfer_link *link,
	int queued,
	uint32_t id,
	uint8_t type,
	struct sftp_client_reply *reply)
{
	int error;

	/* A request that could not be queued failed at once. */
	xfer_link_keep_status(link, 0, NULL, 0);
	if (queued != 0)
		return queued;

	/* Waits for the reply. */
	error = remote_wait(link, id, reply);
	if (error != 0)
		return error;

	/* The client found the reply wanting. */
	if (reply->error != 0)
		return reply->error;

	/* A status is the answer for some requests and the failure of others. */
	if (reply->type == SSH_FXP_STATUS) {
		error = xfer_remote_status(link, reply);
		if (error == 0 && type != SSH_FXP_STATUS)
			return EPROTO;

		/* What the status says, success included. */
		return error;
	}

	/* Any other type must be the one wanted. */
	if (reply->type != type)
		return EPROTO;

	/* Succeeded: the reply carries the answer. */
	return 0;
}

/* Copies the entries of a NAME reply into a list. */
static int
remote_take_entries(
	struct xfer_link *link,
	struct xfer_list *list)
{
	struct sftp_client *client;
	struct ssh_sftp_attrs attrs;
	const uint8_t *name;
	const uint8_t *long_name;
	size_t name_size;
	size_t long_size;
	int error;

	/* Appends one entry after another until the reply is used up. */
	client = xfer_link_client(link);
	for (;;) {
		error = sftp_client_name_next(client, &name, &name_size, &long_name, &long_size, &attrs);
		if (error != 0)
			break;

		/* Keeps the entry. */
		error = xfer_list_add(list, name, name_size, long_name, long_size, &attrs);
		if (error != 0)
			return error;
	}

	/* Succeeded: every entry of the reply is in the list. */
	return 0;
}

/* Matches one component below every base. */
static int
remote_match_component(
	struct xfer_link *link,
	const struct xfer_list *bases,
	const char *component,
	int last,
	struct xfer_list *matches)
{
	size_t index;
	unsigned stops;
	unsigned now;
	int wildcard;
	int error;

	/* A component with a wildcard is matched against the directory; a signal stops between two bases. */
	wildcard = remote_is_wildcard(component);
	stops = xfer_link_stop_requests();
	for (index = 0; index < bases->count; index++) {
		now = xfer_link_stop_requests();
		if (now != stops)
			return EINTR;

		/* Matches below one base. */
		if (wildcard)
			error = remote_match_directory(link, bases->entries[index].name, component, matches);
		else
			error = remote_match_literal(link, bases->entries[index].name, component, last, matches);

		/* A failure ends the component. */
		if (error != 0)
			return error;
	}

	/* Succeeded: matches holds what the component gave. */
	return 0;
}

/* Matches the names of one directory against a component. */
static int
remote_match_directory(
	struct xfer_link *link,
	const char *directory,
	const char *component,
	struct xfer_list *matches)
{
	struct xfer_list listing;
	const struct xfer_entry *entry;
	const char *opened;
	size_t index;
	int usable;
	int differs;
	int error;

	/* Lists the directory; one that cannot be listed matches nothing. */
	memset(&listing, 0, sizeof(listing));
	opened = directory;
	if (opened[0] == '\0')
		opened = ".";

	/* Lists it. */
	error = xfer_remote_list(link, opened, &listing);
	if (error == EPIPE ||
	    error == EINTR ||
	    error == E2BIG ||
	    error == ENOMEM) {
		xfer_list_free(&listing);
		return error;
	}

	/* Takes each usable name that matches. */
	error = 0;
	for (index = 0; index < listing.count && error == 0; index++) {
		entry = &listing.entries[index];
		usable = xfer_entry_name_check((const uint8_t *)entry->name, entry->name_size);
		if (usable == EPROTO)
			matches->refused = 1;

		/* A name that cannot be used is passed over. */
		if (usable != 0)
			continue;

		/* And one the component does not match. */
		differs = fnmatch(component, entry->name, FNM_PERIOD);
		if (differs != 0)
			continue;

		/* Adds the name under the directory. */
		error = remote_add_path(matches, directory, entry->name, entry->name_size, &entry->attrs);
	}

	/* Releases the listing. */
	xfer_list_free(&listing);
	if (error != 0)
		return error;

	/* Succeeded: the names that match are added. */
	return 0;
}

/* Adds directory/component without quoting; the last component must be there. */
static int
remote_match_literal(
	struct xfer_link *link,
	const char *directory,
	const char *component,
	int last,
	struct xfer_list *matches)
{
	struct ssh_sftp_attrs attrs;
	char literal[XFER_PATH_MAX + 1U];
	char path[XFER_PATH_MAX + 1U];
	size_t length;
	int error;

	/* The name the component stands for. */
	remote_unescape(component, literal);
	length = strlen(literal);
	error = xfer_path_join(directory, literal, length, path, sizeof(path));
	if (error != 0)
		return 0;

	/* A component in the middle is checked by what follows it. */
	memset(&attrs, 0, sizeof(attrs));
	if (last) {
		error = xfer_remote_stat(link, path, 0, &attrs);
		if (error == EPIPE || error == EINTR)
			return error;

		/* A name that is not there is not a candidate. */
		if (error != 0)
			return 0;
	}

	/* Adds the path. */
	length = strlen(path);
	error = xfer_list_add(matches, (const uint8_t *)path, length, NULL, 0, &attrs);
	if (error != 0)
		return error;

	/* Succeeded: the path is a candidate. */
	return 0;
}

/* Adds directory/name to a list; a path too long is left out. */
static int
remote_add_path(
	struct xfer_list *list,
	const char *directory,
	const char *name,
	size_t name_size,
	const struct ssh_sftp_attrs *attrs)
{
	char path[XFER_PATH_MAX + 1U];
	size_t length;
	int error;

	/* Joins the two. */
	error = xfer_path_join(directory, name, name_size, path, sizeof(path));
	if (error != 0)
		return 0;

	/* Adds the path. */
	length = strlen(path);
	error = xfer_list_add(list, (const uint8_t *)path, length, NULL, 0, attrs);
	if (error != 0)
		return error;

	/* Succeeded: the path is in the list. */
	return 0;
}

/* Reports whether a pattern has an unquoted wildcard. */
static int
remote_is_wildcard(
	const char *component)
{
	/* Skips each quoted character. */
	while (*component != '\0') {
		if (*component == '\\' && component[1] != '\0') {
			component += 2;
			continue;
		}

		/* One of the three characters of a wildcard. */
		if (*component == '*' ||
		    *component == '?' ||
		    *component == '[')
			return 1;

		/* Passes over a plain character. */
		component++;
	}

	/* A plain name. */
	return 0;
}

/* Copies a component without its quoting backslashes. */
static void
remote_unescape(
	const char *component,
	char *literal)
{
	size_t made;

	/* Keeps the character after each "\", and a "\" that ends the text. */
	made = 0;
	while (*component != '\0') {
		if (*component == '\\' && component[1] != '\0')
			component++;

		/* Copies the character. */
		literal[made] = *component;
		made++;
		component++;
	}

	/* Ends the string, which is never longer than the component. */
	literal[made] = '\0';
}

/* Orders two entries by their names, byte by byte. */
static int
remote_compare(
	const void *first,
	const void *second)
{
	const struct xfer_entry *left;
	const struct xfer_entry *right;
	int order;

	/* The names are strings without NUL inside. */
	left = first;
	right = second;
	order = strcmp(left->name, right->name);

	/* Succeeded: their order. */
	return order;
}

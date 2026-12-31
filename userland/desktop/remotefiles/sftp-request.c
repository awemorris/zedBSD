/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests of the SFTP backend (sftp-request.h) on a signed-in session
 * (sftp-session.h).
 *
 * Every request is on the heap and is matched to its answer by the session.
 * A caller that gives up leaves it; the answer that comes later is then used
 * only to close a handle the server opened for nobody.  The whole of one
 * exchange is under the link's lock, which the wait lets go while it sleeps.
 */

#include "userland/desktop/remotefiles/sftp-request.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

/* The longest words kept of a status, with their NUL: the size of call->detail. */
#define REQUEST_MESSAGE_MAX	256U

/* How long a close waits for a place among the requests under way once its call has ended, in milliseconds. */
#define REQUEST_CLOSE_ROOM_MS	400

/*
 * One request that is waited for.  wanted is the reply type that answers it
 * with data, or SSH_FXP_STATUS; told and message are filled on the link's
 * thread.
 */
struct request_ask {
	struct rf_sftp_ask ask;
	uint8_t wanted;
	struct rf_sftp_told told;
	char message[REQUEST_MESSAGE_MAX];
};

static int request_start(struct rf_sftp *sftp, uint8_t wanted, struct request_ask **ask);
static int request_queue(struct sftp_client *client, const struct rf_sftp_request *request, const char *path, const char *to, uint32_t *id);
static uint8_t request_wanted(enum rf_sftp_kind kind);
static int request_reply(struct rf_sftp_ask *base, const struct sftp_client_reply *reply);
static int request_ignore(struct rf_sftp_ask *base, const struct sftp_client_reply *reply);
static size_t request_utf8_length(const uint8_t *text, size_t size);

/*
 * Sends one request and waits for its answer.
 */
int
rf_sftp_request(
	struct rf_sftp_place *place,
	struct rf_call *call,
	const struct rf_sftp_request *request,
	struct rf_sftp_told *told)
{
	char path[SSH_SFTP_PATH_MAX + 1U];
	char to[SSH_SFTP_PATH_MAX + 1U];
	struct request_ask *ask;
	struct rf_link *link;
	uint8_t wanted;
	int ended;
	int state;
	int error;

	/* Nothing was told yet. */
	memset(told, 0, sizeof(*told));

	/* A call that already ended sends nothing. */
	ended = rf_call_ended(call);
	if (ended != 0)
		return ended;

	/* A dead connection sends nothing, so that no change is left in doubt. */
	state = rf_sftp_state(place->sftp);
	if (state != 0)
		return ENOTCONN;

	/* Builds the paths the server is told before the lock is taken. */
	path[0] = '\0';
	to[0] = '\0';
	if (request->path != NULL) {
		error = rf_sftp_path(place, request->path, path, sizeof(path));
		if (error != 0)
			return error;
	}

	/* The second path of a rename. */
	if (request->to != NULL) {
		error = rf_sftp_path(place, request->to, to, sizeof(to));
		if (error != 0)
			return error;
	}

	/* Queues the request and waits for its answer, all under the link's lock. */
	wanted = request_wanted(request->kind);
	link = rf_sftp_link(place->sftp);
	rf_link_lock(link);

	error = rf_sftp_room(place->sftp, call);
	ask = NULL;
	if (error == 0)
		error = request_start(place->sftp, wanted, &ask);

	/* Queues its packet on the client. */
	if (error == 0)
		error = request_queue(rf_sftp_client(place->sftp), request, path, to, &ask->ask.id);

	/* Sends it and waits for the answer. */
	if (error == 0) {
		rf_sftp_ask_queued(&ask->ask);
		error = rf_sftp_ask_wait(&ask->ask, call);

		/* A change nobody answered may have been done. */
		if (request->change != 0 && (error == ENOTCONN || error == ETIMEDOUT || error == ECANCELED))
			call->unsure = 1;

		/* What the server told, and its words when it refused. */
		*told = ask->told;
		if (error != 0 && ask->message[0] != '\0')
			(void)snprintf(call->detail, sizeof(call->detail), "%s", ask->message);
	}

	/* Lets go of the request; a late answer is thrown away. */
	if (ask != NULL)
		rf_sftp_ask_leave(&ask->ask);

	rf_link_unlock(link);

	/* Reports why the request failed. */
	if (error != 0)
		return error;

	/* Succeeded: told holds the answer. */
	return 0;
}

/*
 * Asks an open file's attributes and closes it.
 */
int
rf_sftp_finish_file(
	struct rf_sftp_place *place,
	struct rf_call *call,
	const struct rf_file *file,
	struct rf_sftp_told *told,
	int *told_attrs)
{
	struct request_ask *attributes;
	struct request_ask *closing;
	struct rf_call last;
	struct rf_link *link;
	struct sftp_client *client;
	int looked;
	int queued;
	int error;

	/* Nothing was told yet. */
	memset(told, 0, sizeof(*told));
	*told_attrs = 0;

	/* Both requests go out together and are waited for in their order. */
	link = rf_sftp_link(place->sftp);
	client = rf_sftp_client(place->sftp);
	rf_link_lock(link);

	/* The attributes, when there is a place for the question. */
	attributes = NULL;
	looked = rf_sftp_room(place->sftp, call);
	if (looked == 0)
		looked = request_start(place->sftp, SSH_FXP_ATTRS, &attributes);

	/* Queues the question of the attributes. */
	if (looked == 0)
		looked = sftp_client_fstat(client, file->handle, file->handle_size, &attributes->ask.id);

	/* Sends it off. */
	if (looked == 0)
		rf_sftp_ask_queued(&attributes->ask);

	/* The close must go out; a call that has ended still gets a short wait for a place. */
	closing = NULL;
	error = rf_sftp_room(place->sftp, call);
	if (error == ECANCELED || error == ETIMEDOUT) {
		rf_call_begin(&last, NULL, REQUEST_CLOSE_ROOM_MS, 0);
		error = rf_sftp_room(place->sftp, &last);
	}

	/* Allocates the close. */
	if (error == 0)
		error = request_start(place->sftp, SSH_FXP_STATUS, &closing);

	/* Queues its packet. */
	if (error == 0)
		error = sftp_client_close_handle(client, file->handle, file->handle_size, &closing->ask.id);

	/* Sends it off if it was queued. */
	queued = 0;
	if (error == 0) {
		queued = 1;
		rf_sftp_ask_queued(&closing->ask);
	}

	/* A file that was written and cannot be closed may not be whole on the server. */
	if (queued == 0 && file->writing != 0)
		call->unsure = 1;

	/* What the server says of the file, when it says. */
	if (attributes != NULL) {
		if (looked == 0)
			looked = rf_sftp_ask_wait(&attributes->ask, call);

		/* Keeps what was told. */
		if (looked == 0) {
			*told = attributes->told;
			*told_attrs = 1;
		}

		/* Lets go of the question. */
		rf_sftp_ask_leave(&attributes->ask);
	}

	/* What the server says of the close; a close left behind is still carried out. */
	if (closing != NULL) {
		if (queued != 0) {
			error = rf_sftp_ask_wait(&closing->ask, call);
			if (error != 0 && closing->message[0] != '\0')
				(void)snprintf(call->detail, sizeof(call->detail), "%s", closing->message);
		}

		/* Lets go of the close. */
		rf_sftp_ask_leave(&closing->ask);
	}

	rf_link_unlock(link);

	/* Reports why the server did not confirm the close. */
	if (error != 0)
		return error;

	/* Succeeded: the handle is closed. */
	return 0;
}

/*
 * Keeps a file that a successful open gave, so that letting go of the
 * connection frees one that is never closed.
 */
void
rf_sftp_keep_file(
	struct rf_sftp_place *place,
	struct rf_file *file)
{
	struct rf_link *link;

	/* The list is guarded by the link's lock, as opens run on several threads. */
	link = rf_sftp_link(place->sftp);
	rf_link_lock(link);

	/* Puts it at the head. */
	file->next = place->files;
	place->files = file;

	rf_link_unlock(link);
}

/*
 * Takes a file out of the place's files and frees it.
 */
void
rf_sftp_drop_file(
	struct rf_sftp_place *place,
	struct rf_file *file)
{
	struct rf_file **at;
	struct rf_link *link;

	/* The list is guarded by the link's lock, which a dead connection still has. */
	link = rf_sftp_link(place->sftp);
	rf_link_lock(link);

	/* Unlinks it from the list. */
	for (at = &place->files; *at != NULL; at = &(*at)->next) {
		if (*at == file) {
			*at = file->next;
			break;
		}
	}

	rf_link_unlock(link);

	/* The handle's memory goes with it. */
	free(file);
}

/*
 * Queues the close of a handle nobody will wait for.
 */
void
rf_sftp_forget_handle(
	struct rf_sftp *sftp,
	const uint8_t *handle,
	size_t size)
{
	struct rf_sftp_ask *ask;
	struct sftp_client *client;
	unsigned room;
	int error;

	/* With no place left the connection's end closes it. */
	client = rf_sftp_client(sftp);
	room = sftp_client_room(client);
	if (room == 0)
		return;

	/* Queues the close and leaves it at once, so its answer is thrown away. */
	error = rf_sftp_ask_new(sftp, sizeof(*ask), request_ignore, &ask);
	if (error != 0)
		return;

	/* Sends the close; its answer is thrown away. */
	error = sftp_client_close_handle(client, handle, size, &ask->id);
	if (error == 0)
		rf_sftp_ask_queued(ask);

	/* Leaves it at once. */
	rf_sftp_ask_leave(ask);
}

/*
 * Makes the path the server is told: the top, and below it the path.
 */
int
rf_sftp_path(
	const struct rf_sftp_place *place,
	const char *path,
	char *out,
	size_t size)
{
	int length;

	/* The top itself is "/" at the root; anything else goes below it. */
	if (path[0] == '\0' && place->top[0] == '\0') {
		length = snprintf(out, size, "/");
	} else if (path[0] == '\0') {
		length = snprintf(out, size, "%s", place->top);
	} else {
		length = snprintf(out, size, "%s/%s", place->top, path);
	}

	/* A path the protocol or the buffer cannot carry is too long. */
	if (length < 0 || (size_t)length >= size || (size_t)length > SSH_SFTP_PATH_MAX)
		return ENAMETOOLONG;

	/* Succeeded: the path. */
	return 0;
}

/*
 * Turns the server's attributes into a file's information.
 */
void
rf_sftp_info(
	const struct ssh_sftp_attrs *attrs,
	struct rf_info *info)
{
	mode_t type;

	/* Nothing is known until the server's flags say so. */
	memset(info, 0, sizeof(*info));

	/* The permissions carry the kind and the mode; without them the kind is not told. */
	if ((attrs->flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0) {
		type = (mode_t)attrs->permissions & S_IFMT;
		if (type == S_IFREG) {
			info->kind = RF_KIND_FILE;
		} else if (type == S_IFDIR) {
			info->kind = RF_KIND_FOLDER;
		} else if (type == S_IFLNK) {
			info->kind = RF_KIND_LINK;
		} else if (type != 0) {
			info->kind = RF_KIND_OTHER;
		}

		/* The mode is told, and so is known. */
		info->mode = attrs->permissions & 07777U;
		info->known |= RF_INFO_MODE;
	}

	/* The size; 0 when the server did not say. */
	if ((attrs->flags & SSH_FILEXFER_ATTR_SIZE) != 0)
		info->size = attrs->size;

	/* The times are whole seconds without a sign, one pair of them. */
	if ((attrs->flags & SSH_FILEXFER_ATTR_ACMODTIME) != 0) {
		info->modified.tv_sec = (time_t)attrs->mtime;
		info->accessed.tv_sec = (time_t)attrs->atime;
		info->known |= RF_INFO_MODIFIED;
		info->known |= RF_INFO_ACCESSED;
	}
}

/*
 * Gives the errno of a status.
 */
int
rf_sftp_status(
	uint32_t code)
{
	/* The codes of version 3; the end of a list or a file is its caller's to tell apart. */
	switch (code) {
	case SSH_FX_OK:
		return 0;
	case SSH_FX_NO_SUCH_FILE:
		return ENOENT;
	case SSH_FX_PERMISSION_DENIED:
		return EACCES;
	case SSH_FX_BAD_MESSAGE:
		return EINVAL;
	case SSH_FX_OP_UNSUPPORTED:
		return EOPNOTSUPP;
	case SSH_FX_NO_CONNECTION:
	case SSH_FX_CONNECTION_LOST:
		return ENOTCONN;
	default:
		break;
	}

	/* A failure and anything unknown is a plain failure. */
	return EIO;
}

/*
 * Copies a status's words as UTF-8 that fits.
 */
void
rf_sftp_message(
	const struct sftp_client_reply *reply,
	char *out,
	size_t size)
{
	const uint8_t *text;
	size_t left;
	size_t used;
	size_t length;

	/* Copies a character at a time while the whole of it fits with the NUL. */
	text = reply->message;
	left = reply->message_size;
	used = 0;
	while (left != 0) {
		length = request_utf8_length(text, left);
		if (length == 0) {
			if (used + 1U >= size)
				break;

			/* A byte that starts no character becomes a question mark. */
			out[used] = '?';
			used++;
			text++;
			left--;
			continue;
		}

		/* Stops before a character that does not fit. */
		if (used + length >= size)
			break;

		/* Copies the character; a control character becomes a space. */
		memcpy(out + used, text, length);
		if (length == 1 && (text[0] < 0x20U || text[0] == 0x7fU))
			out[used] = ' ';

		/* Moves on past it. */
		used += length;
		text += length;
		left -= length;
	}

	/* Ends the words with a NUL. */
	out[used] = '\0';
}

/* Makes a request that is waited for. */
static int
request_start(
	struct rf_sftp *sftp,
	uint8_t wanted,
	struct request_ask **ask)
{
	struct rf_sftp_ask *base;
	struct request_ask *made;
	int error;

	/* The session allocates the whole struct. */
	*ask = NULL;
	error = rf_sftp_ask_new(sftp, sizeof(*made), request_reply, &base);
	if (error != 0)
		return error;

	/* Keeps the reply that answers it. */
	made = (struct request_ask *)base;
	made->wanted = wanted;

	/* Succeeded: the caller queues it. */
	*ask = made;
	return 0;
}

/* Queues the request's packet on the client; 0 or an errno. */
static int
request_queue(
	struct sftp_client *client,
	const struct rf_sftp_request *request,
	const char *path,
	const char *to,
	uint32_t *id)
{
	const uint8_t *name;
	const uint8_t *other;
	const uint8_t *handle;
	size_t length;
	size_t other_length;
	size_t handle_size;
	int error;

	/* The strings and the handle the packet carries. */
	name = (const uint8_t *)path;
	length = strlen(path);
	other = (const uint8_t *)to;
	other_length = strlen(to);
	handle = NULL;
	handle_size = 0;
	if (request->file != NULL) {
		handle = request->file->handle;
		handle_size = request->file->handle_size;
	}

	/* The packet of each kind. */
	switch (request->kind) {
	case RF_SFTP_LSTAT:
		error = sftp_client_lstat(client, name, length, id);
		break;
	case RF_SFTP_STAT:
		error = sftp_client_stat(client, name, length, id);
		break;
	case RF_SFTP_READLINK:
		error = sftp_client_readlink(client, name, length, id);
		break;
	case RF_SFTP_OPEN:
		error = sftp_client_open_file(client, name, length, request->flags, request->attrs, id);
		break;
	case RF_SFTP_OPENDIR:
		error = sftp_client_opendir(client, name, length, id);
		break;
	case RF_SFTP_FSTAT:
		error = sftp_client_fstat(client, handle, handle_size, id);
		break;
	case RF_SFTP_STATVFS:
		error = sftp_client_statvfs(client, name, length, id);
		break;
	case RF_SFTP_FSETSTAT:
		error = sftp_client_fsetstat(client, handle, handle_size, request->attrs, id);
		break;
	case RF_SFTP_FSYNC:
		error = sftp_client_fsync(client, handle, handle_size, id);
		break;
	case RF_SFTP_SETSTAT:
		error = sftp_client_setstat(client, name, length, request->attrs, id);
		break;
	case RF_SFTP_MKDIR:
		error = sftp_client_mkdir(client, name, length, request->attrs, id);
		break;
	case RF_SFTP_REMOVE:
		error = sftp_client_remove(client, name, length, id);
		break;
	case RF_SFTP_RMDIR:
		error = sftp_client_rmdir(client, name, length, id);
		break;
	case RF_SFTP_RENAME:
		error = sftp_client_rename(client, name, length, other, other_length, id);
		break;
	case RF_SFTP_POSIX_RENAME:
		error = sftp_client_posix_rename(client, name, length, other, other_length, id);
		break;
	default:
		error = EINVAL;
		break;
	}

	/* An extension the server did not offer cannot be done. */
	if (error == ENOTSUP)
		error = EOPNOTSUPP;

	/* Reports why the packet could not be queued. */
	if (error != 0)
		return error;

	/* Succeeded: it is queued. */
	return 0;
}

/* Gives the reply type that answers a kind with data, SSH_FXP_STATUS when a status does. */
static uint8_t
request_wanted(
	enum rf_sftp_kind kind)
{
	/* What each kind asks for. */
	switch (kind) {
	case RF_SFTP_LSTAT:
	case RF_SFTP_STAT:
	case RF_SFTP_FSTAT:
		return SSH_FXP_ATTRS;
	case RF_SFTP_READLINK:
		return SSH_FXP_NAME;
	case RF_SFTP_OPEN:
	case RF_SFTP_OPENDIR:
		return SSH_FXP_HANDLE;
	case RF_SFTP_STATVFS:
		return SSH_FXP_EXTENDED_REPLY;
	default:
		break;
	}

	/* The changes are answered by a status. */
	return SSH_FXP_STATUS;
}

/* Copies what an answer told into the request, on the link's thread. */
static int
request_reply(
	struct rf_sftp_ask *base,
	const struct sftp_client_reply *reply)
{
	struct request_ask *ask;
	const uint8_t *name;
	const uint8_t *long_name;
	size_t name_size;
	size_t long_size;
	struct ssh_sftp_attrs attrs;
	int error;

	/* An answer that could not be read fails this request only. */
	ask = (struct request_ask *)base;
	if (reply->error != 0)
		return EIO;

	/* A status answers any request; a success is one only when a status was asked for. */
	if (reply->type == SSH_FXP_STATUS) {
		ask->told.code = reply->code;
		rf_sftp_message(reply, ask->message, sizeof(ask->message));
		error = rf_sftp_status(reply->code);
		if (error == 0 && ask->wanted != SSH_FXP_STATUS)
			error = EIO;

		/* Reports what the status means to the caller. */
		return error;
	}

	/* Only the reply type asked for answers. */
	if (reply->type != ask->wanted)
		return EIO;

	/* What each answer carries. */
	switch (reply->type) {
	case SSH_FXP_HANDLE:
		/* A handle nobody waits for is closed again. */
		if (base->left != 0) {
			rf_sftp_forget_handle(base->sftp, reply->handle, reply->handle_size);
			return 0;
		}

		/* Keeps the handle for the caller. */
		memcpy(ask->told.handle, reply->handle, reply->handle_size);
		ask->told.handle_size = reply->handle_size;
		return 0;
	case SSH_FXP_ATTRS:
		ask->told.attrs = reply->attrs;
		return 0;
	case SSH_FXP_NAME:
		error = sftp_client_name_next(rf_sftp_client(base->sftp), &name, &name_size, &long_name, &long_size, &attrs);
		if (error != 0 || name_size > SSH_SFTP_PATH_MAX)
			return EIO;

		/* Keeps the text for the caller. */
		memcpy(ask->told.text, name, name_size);
		ask->told.text[name_size] = '\0';
		return 0;
	case SSH_FXP_EXTENDED_REPLY:
		ask->told.space = reply->space;
		return 0;
	default:
		break;
	}

	/* Nothing else answers these requests. */
	return EIO;
}

/* Throws an answer away. */
static int
request_ignore(
	struct rf_sftp_ask *base,
	const struct sftp_client_reply *reply)
{
	/* Nobody waits for a close that was queued and left. */
	(void)base;
	(void)reply;

	/* Succeeded: the answer is dropped. */
	return 0;
}

/* Gives the length of the UTF-8 character at the start of text, 0 when it is not one. */
static size_t
request_utf8_length(
	const uint8_t *text,
	size_t size)
{
	size_t length;
	size_t index;
	uint8_t first;

	/* The first byte says how many follow. */
	first = text[0];
	if (first < 0x80U)
		return 1;

	/* Two, three or four bytes by the first. */
	if (first >= 0xc2U && first <= 0xdfU) {
		length = 2;
	} else if (first >= 0xe0U && first <= 0xefU) {
		length = 3;
	} else if (first >= 0xf0U && first <= 0xf4U) {
		length = 4;
	} else {
		return 0;
	}

	/* A character cut off by the end is not one. */
	if (length > size)
		return 0;

	/* Each following byte is 10xxxxxx. */
	for (index = 1; index < length; index++) {
		if ((text[index] & 0xc0U) != 0x80U)
			return 0;
	}

	/* The forms that are too long, a surrogate or past the last character are refused. */
	if (first == 0xe0U && text[1] < 0xa0U)
		return 0;

	/* A surrogate is not a character. */
	if (first == 0xedU && text[1] > 0x9fU)
		return 0;

	/* Too long a form of a four byte character is refused. */
	if (first == 0xf0U && text[1] < 0x90U)
		return 0;

	/* Past the last character is refused. */
	if (first == 0xf4U && text[1] > 0x8fU)
		return 0;

	/* Succeeded: a whole character. */
	return length;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the SMB backend (backend.h) on a signed-in connection
 * (smb-connect.h).  The server object is the struct rf_smb_server itself.
 *
 * The backend reads only: every function that changes the server answers
 * EROFS.  A link or a junction the server lets be opened is shown as what it
 * leads to, in a list as in a look.  Names are given to the caller with no
 * lock held.
 *
 * The read of a file is in smb-read.c.
 */

#include "userland/desktop/remotefiles/smb.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The port of SMB. */
#define SMB_PORT		445U

/* The step of the server's times: 100 ns. */
#define SMB_TIME_GRAIN_NS	100UL

/* The longest name in a folder, in bytes of UTF-8. */
#define SMB_NAME_MOST		255U

/* The permissions shown: SMB has none of its own, so these say what a program may do. */
#define SMB_MODE_FOLDER		0755U
#define SMB_MODE_FILE		0644U
#define SMB_MODE_LOCKED		0444U

/* One request other than a READ or a WRITE; a list's names are copied by the reply. */
struct smb_ask {
	struct rf_smb_ask ask;
	int answered;			/* the reply came */
	struct smb_client_reply reply;	/* without data */
	uint8_t *data;			/* reply.size bytes, or NULL */
};

static int smb_open_server(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, void **server);
static void smb_stop_server(void *server);
static void smb_close_server(void *server);
static int smb_state_server(void *server);
static void smb_server_abilities(void *server, struct rf_abilities *abilities);
static int smb_list(void *server, struct rf_call *call, const char *path, int (*each)(void *context, const char *name, const struct rf_info *info), void *context);
static int smb_look(void *server, struct rf_call *call, const char *path, int follow, struct rf_info *info);
static int smb_read_link(void *server, struct rf_call *call, const char *path, char *target, size_t size);
static int smb_open_file(void *server, struct rf_call *call, const char *path, unsigned flags, unsigned mode, struct rf_info *info, struct rf_file **file);
static int smb_write(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, const void *bytes, size_t size);
static int smb_resize(void *server, struct rf_call *call, struct rf_file *file, uint64_t size);
static int smb_flush(void *server, struct rf_call *call, struct rf_file *file);
static int smb_close_file(void *server, struct rf_call *call, struct rf_file *file, struct rf_info *info);
static int smb_set(void *server, struct rf_call *call, const char *path, unsigned which, const struct rf_info *info);
static int smb_make_folder(void *server, struct rf_call *call, const char *path, unsigned mode);
static int smb_remove_file(void *server, struct rf_call *call, const char *path);
static int smb_remove_folder(void *server, struct rf_call *call, const char *path);
static int smb_rename(void *server, struct rf_call *call, const char *from, const char *to, unsigned flags);
static int smb_space(void *server, struct rf_call *call, uint64_t *total, uint64_t *left);

/* The SMB protocol's table; a constant that lives as long as the program. */
const struct rf_backend rf_smb_backend = {
	"smb",
	"SMB",
	SMB_PORT,
	RF_FIELD_USER | RF_FIELD_PASSWORD | RF_FIELD_DOMAIN | RF_FIELD_PLACE | RF_FIELD_FOLDER | RF_FIELD_PORT,
	smb_open_server,
	smb_stop_server,
	smb_close_server,
	smb_state_server,
	smb_server_abilities,
	rf_smb_browse,
	smb_list,
	smb_look,
	smb_read_link,
	smb_open_file,
	rf_smb_read,
	smb_write,
	smb_resize,
	smb_flush,
	smb_close_file,
	smb_set,
	smb_make_folder,
	smb_remove_file,
	smb_remove_folder,
	smb_rename,
	smb_space
};

static void smb_lost_words(struct rf_call *call);
static int smb_queue(struct smb_client *client, uint32_t tree, const struct rf_smb_request *request, uint32_t *id);
static int smb_answer(struct rf_smb_ask *base, const struct smb_client_reply *reply);
static void smb_answer_release(struct rf_smb_ask *base);
static void smb_drop_locked(struct rf_smb_server *server, const struct smb_handle *handle);
static void smb_convert(const struct smb_info *from, struct rf_info *info);
static void smb_time(const struct timespec *time, unsigned flag, struct timespec *out, struct rf_info *info);
static int smb_entries(struct rf_smb_server *server, struct rf_call *call, const char *folder, const uint8_t *data, size_t size, int (*each)(void *context, const char *name, const struct rf_info *info), void *context);
static int smb_follow_entry(struct rf_smb_server *server, struct rf_call *call, const char *folder, const char *name, struct smb_info *entry);

/*
 * Gives the errno of an answer's status, or of the answer's error when the
 * status is success, and writes the status's name into the detail.
 */
int
rf_smb_status(
	struct rf_call *call,
	uint32_t status,
	int error)
{
	const char *name;
	int refused;

	/* An answer that could not be read fails this request only. */
	if (status == 0)
		return error;

	/* The server's own status, by its name or its number. */
	name = smb_status_name(status);
	if (name != NULL) {
		(void)snprintf(call->detail, sizeof(call->detail), "%s", name);
	} else {
		(void)snprintf(call->detail, sizeof(call->detail), "%08x", (unsigned)status);
	}
	refused = smb_status_errno(status);
	if (refused == 0)
		refused = EIO;

	/* Reports why the server refused. */
	return refused;
}

/*
 * Tells whether the connection has ended, so that nothing is queued on it.
 */
int
rf_smb_dead(
	struct rf_smb_server *server)
{
	int state;

	/* The connection keeps the reason; the caller only needs to know it ended. */
	state = rf_smb_state(server->smb);
	if (state != 0)
		return ENOTCONN;

	/* Succeeded: the connection works. */
	return 0;
}

/*
 * Gives the errno of a request that could not be queued.
 */
int
rf_smb_queue_error(
	int error)
{
	/* What the request itself lacked stays; anything else is the reason the connection ended, which its state keeps. */
	if (error == 0 || error == EAGAIN || error == EINVAL || error == ENAMETOOLONG || error == ENOMEM)
		return error;

	/* Reports that the connection ended. */
	return ENOTCONN;
}

/*
 * Puts the folder of the top in front of a path.
 */
int
rf_smb_path(
	const struct rf_smb_server *server,
	struct rf_call *call,
	const char *path,
	char *full,
	size_t size)
{
	const char *parting;
	int written;

	/* Only a share has files. */
	if (server->has_tree == 0) {
		(void)snprintf(call->detail, sizeof(call->detail), "%s", "share: none");
		return ENOENT;
	}

	/* A "/" parts the folder from the path when both are there. */
	parting = "";
	if (server->folder[0] != '\0' && path[0] != '\0')
		parting = "/";
	written = snprintf(full, size, "%s%s%s", server->folder, parting, path);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* Succeeded: the path under the share. */
	return 0;
}

/*
 * Queues a request, waiting while the client has no room, and waits for its
 * answer.  A change that was queued and not answered sets call->unsure; the
 * server may still carry it out.
 */
int
rf_smb_request(
	struct rf_smb_server *server,
	struct rf_call *call,
	struct rf_smb_request *request,
	struct smb_client_reply *reply,
	uint8_t **data)
{
	struct rf_smb_ask *base;
	struct smb_ask *ask;
	int answered;
	int error;

	/* Nothing is queued or answered yet. */
	request->queued = 0;
	if (data != NULL)
		*data = NULL;
	memset(reply, 0, sizeof(*reply));
	answered = 0;

	/* A connection that ended gets nothing more. */
	error = rf_smb_dead(server);
	if (error != 0) {
		smb_lost_words(call);
		return error;
	}

	/* The request is queued with the lock held. */
	rf_smb_lock(server->smb);

	error = rf_smb_ask_new(server->smb, sizeof(*ask), smb_answer, &base);
	if (error != 0) {
		rf_smb_unlock(server->smb);
		return error;
	}
	ask = (struct smb_ask *)base;
	base->release = smb_answer_release;
	for (;;) {
		error = smb_queue(rf_smb_client(server->smb), server->tree, request, &base->id);
		if (error != EAGAIN) {
			error = rf_smb_queue_error(error);
			break;
		}

		error = rf_smb_again(server->smb, call);
		if (error != 0)
			break;
	}

	/* The answer is copied out while the lock is still held. */
	if (error == 0) {
		rf_smb_ask_queued(base);
		request->queued = 1;
		error = rf_smb_ask_wait(base, call);
	}
	if (base->wait.done != 0) {
		answered = ask->answered;
		*reply = ask->reply;
		if (error == 0 && data != NULL) {
			*data = ask->data;
			ask->data = NULL;
		} else if (error != 0 && reply->has_handle != 0) {
			rf_smb_drop(server->smb, &reply->handle);
		}
	}
	rf_smb_ask_leave(base);

	rf_smb_unlock(server->smb);

	/* A change that went without an answer that says what came of it may have happened. */
	if (request->changes != 0 && request->queued != 0) {
		if (answered == 0 || reply->error != 0)
			call->unsure = 1;
	}

	/* The connection that went away has no words of its own here. */
	if (error == ENOTCONN)
		smb_lost_words(call);

	/* Succeeded or not: whether the server answered. */
	return error;
}

/* Connects and signs in. */
static int
smb_open_server(
	const struct rf_target *target,
	const struct rf_asker *asker,
	struct rf_call *call,
	void **server)
{
	struct rf_smb_server *made;
	int error;

	/* The connection with its top is the server object. */
	*server = NULL;
	error = rf_smb_connect(target, asker, call, &made);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns it. */
	*server = made;
	return 0;
}

/* Makes every call under way return. */
static void
smb_stop_server(
	void *server)
{
	struct rf_smb_server *place;

	/* The connection wakes whoever waits. */
	place = server;
	rf_smb_stop(place->smb);
}

/* Ends the connection and lets go of the files still open. */
static void
smb_close_server(
	void *server)
{
	struct rf_smb_server *place;
	struct rf_file *file;

	/* No call is under way, so the list needs no lock; the server closes the handles with the connection. */
	place = server;
	while (place->files != NULL) {
		file = place->files;
		place->files = file->next;
		free(file);
	}

	/* The connection itself. */
	rf_smb_disconnect(place);
}

/* Tells why the connection ended, 0 while it works. */
static int
smb_state_server(
	void *server)
{
	struct rf_smb_server *place;
	int state;

	/* The connection keeps the reason. */
	place = server;
	state = rf_smb_state(place->smb);

	/* Succeeded: 0 or why it ended. */
	return state;
}

/* Gives what the server can do. */
static void
smb_server_abilities(
	void *server,
	struct rf_abilities *abilities)
{
	struct rf_smb_server *place;
	struct smb_client_facts facts;

	/* The sizes of one read and one write were agreed at the sign-in. */
	place = server;
	rf_smb_lock(place->smb);

	smb_client_facts(rf_smb_client(place->smb), &facts);

	rf_smb_unlock(place->smb);

	/* Writing is offered to the framework only when the rest of the changes are; names that differ only in case are one. */
	memset(abilities, 0, sizeof(*abilities));
	abilities->can = RF_CAN_FOLD | RF_CAN_SPACE | RF_CAN_BROWSE | RF_CAN_TIME | RF_CAN_FLUSH;
	abilities->time_grain_ns = SMB_TIME_GRAIN_NS;
	abilities->read_best = facts.read_max;
	abilities->write_best = facts.write_max;
	abilities->name_max = SMB_NAME_MOST;
	abilities->read_only = 1;
}

/* Tells each name of a folder. */
static int
smb_list(
	void *server,
	struct rf_call *call,
	const char *path,
	int (*each)(void *context, const char *name, const struct rf_info *info),
	void *context)
{
	struct rf_smb_server *place;
	struct rf_smb_request request;
	struct smb_client_reply reply;
	struct smb_handle handle;
	char full[RF_SMB_PATH_ROOM];
	uint8_t *data;
	int held;
	int error;

	/* The folder's path under the share. */
	place = server;
	error = rf_smb_path(place, call, path, full, sizeof(full));
	if (error != 0)
		return error;

	/* Opens the folder and takes its first names. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SMB_LIST;
	request.path = full;
	error = rf_smb_request(place, call, &request, &reply, &data);
	if (error != 0)
		return error;

	/* The handle must be closed whatever the status says. */
	held = reply.has_handle;
	handle = reply.handle;

	/* Takes the names of each answer, then asks for the next. */
	for (;;) {
		error = rf_smb_status(call, reply.status, reply.error);
		if (error == 0)
			error = smb_entries(place, call, full, data, reply.size, each, context);
		free(data);
		data = NULL;
		if (error != 0 || reply.end != 0)
			break;

		/* A call that ended asks nothing more. */
		error = rf_call_ended(call);
		if (error != 0)
			break;

		/* Only the answer of an opened folder can go on. */
		if (held == 0) {
			error = EIO;
			break;
		}

		/* The next names. */
		request.kind = RF_SMB_LIST_NEXT;
		request.handle = &handle;
		error = rf_smb_request(place, call, &request, &reply, &data);
		if (error != 0)
			break;
	}

	/* Lets the folder go without waiting. */
	if (held != 0)
		smb_drop_locked(place, &handle);

	/* Reports why the list is not whole. */
	if (error != 0)
		return error;

	/* Succeeded: every name was told. */
	return 0;
}

/* Tells what a name is; a link or a junction is told as what it leads to whatever follow says. */
static int
smb_look(
	void *server,
	struct rf_call *call,
	const char *path,
	int follow,
	struct rf_info *info)
{
	struct rf_smb_server *place;
	struct smb_info looked;
	char full[RF_SMB_PATH_ROOM];
	int error;

	/* The list and the look must tell the same kind, so follow changes nothing. */
	(void)follow;
	place = server;
	error = rf_smb_path(place, call, path, full, sizeof(full));
	if (error != 0)
		return error;

	/* Looks at the name, once more when the server says it is not there: a name being replaced can be missing for a moment. */
	error = rf_smb_look_path(place, call, full, &looked);
	if (error == ENOENT) {
		call->detail[0] = '\0';
		error = rf_smb_look_path(place, call, full, &looked);
	}

	if (error != 0)
		return error;

	/* Succeeded: info is filled. */
	smb_convert(&looked, info);
	return 0;
}

/* No name is ever told as a link, so there is nothing to read. */
static int
smb_read_link(
	void *server,
	struct rf_call *call,
	const char *path,
	char *target,
	size_t size)
{
	/* Nothing of the server is asked. */
	(void)server;
	(void)call;
	(void)path;
	(void)target;
	(void)size;

	/* Reports that the name is no link. */
	return EINVAL;
}

/* Opens a file to read or to write, making it when RF_OPEN_NEW asks. */
static int
smb_open_file(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned flags,
	unsigned mode,
	struct rf_info *info,
	struct rf_file **file)
{
	struct rf_smb_server *place;
	struct rf_smb_request request;
	struct smb_client_reply reply;
	struct rf_file *made;
	char full[RF_SMB_PATH_ROOM];
	int tries;
	int error;

	/* Nothing is open yet; the server keeps no mode, so a new file's is of no use. */
	*file = NULL;
	(void)mode;

	/* The file's path under the share. */
	place = server;
	error = rf_smb_path(place, call, path, full, sizeof(full));
	if (error != 0)
		return error;

	/* The share itself is a folder. */
	if (full[0] == '\0')
		return EISDIR;

	/* Allocates first, so that no handle is opened that cannot be kept. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* What is asked for; only making changes the server. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SMB_OPEN;
	request.path = full;
	if ((flags & RF_OPEN_READ) != 0)
		request.open |= SMB_OPEN_READ;
	if ((flags & RF_OPEN_WRITE) != 0)
		request.open |= SMB_OPEN_WRITE;
	if ((flags & RF_OPEN_NEW) != 0) {
		request.open |= SMB_OPEN_NEW;
		request.changes = 1;
	}

	/* A server may answer "no such name" once for a name that is there while another replaces it. */
	for (tries = 0; ; tries++) {
		error = rf_smb_request(place, call, &request, &reply, NULL);
		if (error == 0) {
			error = rf_smb_status(call, reply.status, reply.error);
			if (error != 0 && reply.has_handle != 0)
				smb_drop_locked(place, &reply.handle);
		}

		if (error != ENOENT || tries != 0)
			break;

		/* A name that is being made is never asked for twice. */
		if ((flags & RF_OPEN_NEW) != 0)
			break;
		call->detail[0] = '\0';
	}

	/* The file must have been given. */
	if (error == 0 && reply.has_handle == 0)
		error = EIO;
	if (error != 0) {
		free(made);
		return error;
	}

	/* A folder is not read or written as a file, and nothing else is at all. */
	if (reply.info.kind != SMB_KIND_FILE) {
		smb_drop_locked(place, &reply.handle);
		free(made);
		if (reply.info.kind == SMB_KIND_FOLDER)
			return EISDIR;
		return EOPNOTSUPP;
	}

	/* Keeps the file, so that a close of the server frees it. */
	made->handle = reply.handle;
	smb_convert(&reply.info, &made->info);
	if ((flags & RF_OPEN_WRITE) != 0)
		made->writing = 1;
	rf_smb_lock(place->smb);

	made->next = place->files;
	if (place->files != NULL)
		place->files->previous = made;
	place->files = made;

	rf_smb_unlock(place->smb);

	/* Succeeded: the caller owns the file. */
	*info = made->info;
	*file = made;
	return 0;
}

/* Writes nothing: the backend reads only. */
static int
smb_write(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	/* Nothing of the server is asked. */
	(void)server;
	(void)call;
	(void)file;
	(void)offset;
	(void)bytes;
	(void)size;

	/* Reports that nothing may be written. */
	return EROFS;
}

/* Changes no size. */
static int
smb_resize(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t size)
{
	/* Nothing of the server is asked. */
	(void)server;
	(void)call;
	(void)file;
	(void)size;

	/* Reports that nothing may be changed. */
	return EROFS;
}

/* A file that is only read has nothing to flush. */
static int
smb_flush(
	void *server,
	struct rf_call *call,
	struct rf_file *file)
{
	/* Nothing of the server is asked. */
	(void)server;
	(void)call;
	(void)file;

	/* Succeeded: nothing was written. */
	return 0;
}

/*
 * Closes a file and tells what it is after.  A file that was only read loses
 * nothing when the close fails, so the answer is 0 whatever the server said.
 * A written file tells the close's refusal, or the lack of an answer: what the
 * server holds of it is then not known, and its facts are told only by a close
 * the server answered.
 */
static int
smb_close_file(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	struct rf_info *info)
{
	struct rf_smb_server *place;
	struct rf_smb_request request;
	struct smb_client_reply reply;
	int error;

	/* Asks the server to close the handle and tell the facts. */
	place = server;
	memset(&request, 0, sizeof(request));
	request.kind = RF_SMB_CLOSE;
	request.handle = &file->handle;
	request.changes = file->writing;
	error = rf_smb_request(place, call, &request, &reply, NULL);

	/* A close that was never queued goes when there is room. */
	if (error != 0 && request.queued == 0)
		smb_drop_locked(place, &file->handle);

	/* What the open told stands for a file only read when the server says no more. */
	if (file->writing == 0) {
		*info = file->info;
		if (error == 0 && reply.status == 0 && (reply.info.have & SMB_INFO_SIZE) != 0) {
			smb_convert(&reply.info, info);
			info->kind = file->info.kind;
		}

		error = 0;
	} else {
		/* A written file's facts before the close are of no use after it. */
		memset(info, 0, sizeof(*info));
		if (error == 0)
			error = rf_smb_status(call, reply.status, reply.error);
		if (error == 0 && (reply.info.have & SMB_INFO_SIZE) != 0) {
			smb_convert(&reply.info, info);
			info->kind = file->info.kind;
		}
	}

	/* The file leaves the list whatever the answer was. */
	rf_smb_lock(place->smb);

	if (file->previous != NULL) {
		file->previous->next = file->next;
	} else {
		place->files = file->next;
	}

	if (file->next != NULL)
		file->next->previous = file->previous;

	rf_smb_unlock(place->smb);

	free(file);

	/* Reports why the written bytes may not all be there. */
	if (error != 0)
		return error;

	/* Succeeded: the file is gone. */
	return 0;
}

/* Changes no attribute. */
static int
smb_set(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned which,
	const struct rf_info *info)
{
	/* Nothing of the server is asked. */
	(void)server;
	(void)call;
	(void)path;
	(void)which;
	(void)info;

	/* Reports that nothing may be changed. */
	return EROFS;
}

/* Makes no folder. */
static int
smb_make_folder(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned mode)
{
	/* Nothing of the server is asked. */
	(void)server;
	(void)call;
	(void)path;
	(void)mode;

	/* Reports that nothing may be made. */
	return EROFS;
}

/* Removes no file. */
static int
smb_remove_file(
	void *server,
	struct rf_call *call,
	const char *path)
{
	/* Nothing of the server is asked. */
	(void)server;
	(void)call;
	(void)path;

	/* Reports that nothing may be removed. */
	return EROFS;
}

/* Removes no folder. */
static int
smb_remove_folder(
	void *server,
	struct rf_call *call,
	const char *path)
{
	/* Nothing of the server is asked. */
	(void)server;
	(void)call;
	(void)path;

	/* Reports that nothing may be removed. */
	return EROFS;
}

/* Renames nothing. */
static int
smb_rename(
	void *server,
	struct rf_call *call,
	const char *from,
	const char *to,
	unsigned flags)
{
	/* Nothing of the server is asked. */
	(void)server;
	(void)call;
	(void)from;
	(void)to;
	(void)flags;

	/* Reports that nothing may be renamed. */
	return EROFS;
}

/* Tells the space of the share. */
static int
smb_space(
	void *server,
	struct rf_call *call,
	uint64_t *total,
	uint64_t *left)
{
	struct rf_smb_server *place;
	struct rf_smb_request request;
	struct smb_client_reply reply;
	int error;

	/* A server without a share has no space to tell. */
	place = server;
	if (place->has_tree == 0) {
		(void)snprintf(call->detail, sizeof(call->detail), "%s", "share: none");
		return ENOENT;
	}

	/* Asks the share's file system. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SMB_SPACE;
	error = rf_smb_request(place, call, &request, &reply, NULL);
	if (error == 0)
		error = rf_smb_status(call, reply.status, reply.error);
	if (error != 0)
		return error;

	/* What this account may still use. */
	*total = reply.space.total;
	*left = reply.space.available;

	/* Succeeded: the space. */
	return 0;
}

/* Says that the connection was lost, when nothing said why. */
static void
smb_lost_words(
	struct rf_call *call)
{
	/* The first words are the server's own, which stay. */
	if (call->detail[0] == '\0')
		(void)snprintf(call->detail, sizeof(call->detail), "%s", "connection lost");
}

/* Queues one request on the client. */
static int
smb_queue(
	struct smb_client *client,
	uint32_t tree,
	const struct rf_smb_request *request,
	uint32_t *id)
{
	int error;

	/* The request's own call of the client. */
	switch (request->kind) {
	case RF_SMB_LIST:
		error = smb_client_list(client, tree, request->path, id);
		break;
	case RF_SMB_LIST_NEXT:
		error = smb_client_list_next(client, request->handle, id);
		break;
	case RF_SMB_OPEN:
		error = smb_client_create(client, tree, request->path, request->open, 0, id);
		break;
	case RF_SMB_CLOSE:
		error = smb_client_close_handle(client, request->handle, id);
		break;
	case RF_SMB_SPACE:
		error = smb_client_space(client, tree, id);
		break;
	case RF_SMB_FLUSH:
		error = smb_client_flush(client, request->handle, id);
		break;
	case RF_SMB_SET:
		error = smb_client_set(client, request->handle, request->change, id);
		break;
	case RF_SMB_SET_PATH:
		error = smb_client_set_path(client, tree, request->path, request->change, id);
		break;
	case RF_SMB_LOOK:
		error = smb_client_look(client, tree, request->path, id);
		break;
	default:
		error = EINVAL;
		break;
	}

	/* Succeeded or not: whether it was queued. */
	return error;
}

/* Copies what an answer told into the request, on the link's thread. */
static int
smb_answer(
	struct rf_smb_ask *base,
	const struct smb_client_reply *reply)
{
	struct smb_ask *ask;

	/* The data of the reply does not outlive it. */
	ask = (struct smb_ask *)base;
	ask->answered = 1;
	ask->reply = *reply;
	ask->reply.data = NULL;
	ask->reply.size = 0;

	/* Only a list's names are read by the caller. */
	if (reply->type != SMB_REPLY_LIST || reply->status != 0 || reply->size == 0)
		return 0;

	/* Keeps a copy of them. */
	ask->data = malloc(reply->size);
	if (ask->data == NULL)
		return ENOMEM;
	memcpy(ask->data, reply->data, reply->size);
	ask->reply.size = reply->size;

	/* Succeeded: the caller reads the status and the names. */
	return 0;
}

/* Frees the names nobody took. */
static void
smb_answer_release(
	struct rf_smb_ask *base)
{
	struct smb_ask *ask;

	/* NULL when the caller took them. */
	ask = (struct smb_ask *)base;
	free(ask->data);
}

/* Closes a handle without waiting, taking the lock. */
static void
smb_drop_locked(
	struct rf_smb_server *server,
	const struct smb_handle *handle)
{
	/* The close is queued as soon as there is room. */
	rf_smb_lock(server->smb);

	rf_smb_drop(server->smb, handle);

	rf_smb_unlock(server->smb);
}

/* Turns the facts of SMB into those of the framework. */
static void
smb_convert(
	const struct smb_info *from,
	struct rf_info *info)
{
	/* The kind. */
	memset(info, 0, sizeof(*info));
	switch (from->kind) {
	case SMB_KIND_FILE:
		info->kind = RF_KIND_FILE;
		break;
	case SMB_KIND_FOLDER:
		info->kind = RF_KIND_FOLDER;
		break;
	default:
		info->kind = RF_KIND_OTHER;
		break;
	}

	/* The size and the times the server told; a time it does not keep is 0. */
	if ((from->have & SMB_INFO_SIZE) != 0)
		info->size = from->size;
	if ((from->have & SMB_INFO_TIMES) != 0) {
		smb_time(&from->modified, RF_INFO_MODIFIED, &info->modified, info);
		smb_time(&from->changed, RF_INFO_CHANGED, &info->changed, info);
		smb_time(&from->accessed, RF_INFO_ACCESSED, &info->accessed, info);
	}

	/* The identity, when the server told one. */
	if ((from->have & SMB_INFO_ID) != 0) {
		info->id = from->file_id;
		info->known |= RF_INFO_ID;
	}

	/* The permissions; the read-only attribute of a folder does not mean that nothing may be written in it. */
	info->mode = SMB_MODE_FILE;
	if (info->kind == RF_KIND_FOLDER) {
		info->mode = SMB_MODE_FOLDER;
	} else if ((from->have & SMB_INFO_ATTRIBUTES) != 0 && (from->attributes & SMB_ATTRIBUTE_READ_ONLY) != 0) {
		info->mode = SMB_MODE_LOCKED;
	}
	info->known |= RF_INFO_MODE;
}

/* Keeps a time the server told. */
static void
smb_time(
	const struct timespec *time,
	unsigned flag,
	struct timespec *out,
	struct rf_info *info)
{
	/* 0.0 says that the server keeps none. */
	if (time->tv_sec == 0 && time->tv_nsec == 0)
		return;

	*out = *time;
	info->known |= flag;
}

/* Gives each name of one answer of a list to the caller, with no lock held. */
static int
smb_entries(
	struct rf_smb_server *server,
	struct rf_call *call,
	const char *folder,
	const uint8_t *data,
	size_t size,
	int (*each)(void *context, const char *name, const struct rf_info *info),
	void *context)
{
	struct smb_info entry;
	struct rf_info info;
	char name[SMB_NAME_MOST + 1U];
	size_t offset;
	int error;

	/* Tells the framework that the server is answering. */
	if (size != 0)
		rf_call_progress(call);

	/* Each entry in turn. */
	offset = 0;
	for (;;) {
		error = smb_list_entry(data, size, &offset, name, &entry, NULL);
		if (error == EAGAIN)
			break;
		if (error != 0)
			return error;

		/* A link is shown as what it leads to. */
		error = smb_follow_entry(server, call, folder, name, &entry);
		if (error != 0)
			return error;
		smb_convert(&entry, &info);
		error = each(context, name, &info);
		if (error != 0)
			return error;
	}

	/* Succeeded: the entries were told. */
	return 0;
}

/*
 * Replaces the facts of a listed link or junction with those of what it leads
 * to, when the server lets it be opened; otherwise the entry stays as it is,
 * which the framework does not show.  A server that follows links in its lists
 * has already done this.
 */
static int
smb_follow_entry(
	struct rf_smb_server *server,
	struct rf_call *call,
	const char *folder,
	const char *name,
	struct smb_info *entry)
{
	struct smb_info looked;
	struct rf_call probe;
	char child[RF_SMB_PATH_ROOM];
	const char *parting;
	int written;
	int error;

	/* Only a link and a junction are looked into. */
	if (entry->kind != SMB_KIND_OTHER || (entry->have & SMB_INFO_TAG) == 0)
		return 0;
	if (entry->reparse_tag != RF_SMB_TAG_SYMLINK && entry->reparse_tag != RF_SMB_TAG_JUNCTION)
		return 0;

	/* The entry's path; one too long stays as it is. */
	parting = "";
	if (folder[0] != '\0')
		parting = "/";
	written = snprintf(child, sizeof(child), "%s%s%s", folder, parting, name);
	if (written < 0 || (size_t)written >= sizeof(child))
		return 0;

	/* Looks with a call of its own, whose words are of no use to the list. */
	probe = *call;
	error = rf_smb_look_path(server, &probe, child, &looked);
	if (error == ENOTCONN || error == ETIMEDOUT || error == ECANCELED)
		return error;
	if (error != 0)
		return 0;

	/* Succeeded: what the link leads to is told. */
	*entry = looked;
	return 0;
}

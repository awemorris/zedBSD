/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The functions of the SFTP backend that change the server (sftp.h): opening
 * to write, writing, resizing, flushing, setting attributes, making and
 * removing folders and files, and renaming.  Looking at an open file is here
 * with the setting of its attributes.
 *
 * A write keeps up to 32 WRITEs under way, as a read does with READs.  A
 * change that was sent and got no answer sets call->unsure, since the server
 * may have done it.  A server's plain failure is looked into: what the names
 * are now tells EEXIST, EISDIR, ENOTDIR and ENOTEMPTY apart, and the space of
 * the file system tells a full or a read-only one.
 */

#include "userland/desktop/remotefiles/sftp.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "userland/desktop/remotefiles/sftp-connect.h"
#include "userland/desktop/remotefiles/sftp-request.h"

/* The most WRITEs one write keeps under way. */
#define WRITE_AHEAD		32U

/* The places left to other callers before another WRITE is added to a write that has one. */
#define WRITE_ROOM_LEFT		8U

/* The longest words kept of a status, with their NUL: the size of call->detail. */
#define WRITE_MESSAGE_MAX	256U

/* The read-only bit of statvfs@openssh.com's flags. */
#define WRITE_STATVFS_RDONLY	0x1U

/* The largest time a version 3 server can be told, in seconds. */
#define WRITE_TIME_MOST		0xffffffffULL

/* One WRITE under way; the client has copied its bytes. */
struct write_ask {
	struct rf_sftp_ask ask;
	uint64_t end;			/* one past the bytes it writes */
	int answered;			/* the server said what became of it */
	char message[WRITE_MESSAGE_MAX];
};

/*
 * What one write carries: the ring of WRITEs under way, head first, and the
 * bytes to write.  Used by one thread with the link's lock held.
 */
struct writing {
	struct rf_sftp_place *place;
	const struct rf_file *file;
	struct write_ask *ring[WRITE_AHEAD];
	unsigned head;
	unsigned count;
	uint64_t offset;		/* where the first byte goes */
	const uint8_t *bytes;
	size_t size;
	size_t queued;			/* the bytes sent in WRITEs so far */
};

/* What a look for a name in a folder found. */
struct first_name {
	int found;
};

static int write_dead(struct rf_sftp_place *place);
static int write_fill(struct writing *writing, struct rf_call *call);
static int write_queue(struct writing *writing, size_t length, struct write_ask **ask);
static int write_reply(struct rf_sftp_ask *base, const struct sftp_client_reply *reply);
static int write_full(struct rf_sftp_place *place, struct rf_call *call, int error);
static int write_exists(struct rf_sftp_place *place, struct rf_call *call, const char *path, enum rf_kind *kind);
static int write_times(struct rf_sftp_place *place, struct rf_call *call, const char *path, struct rf_file *file, unsigned which, const struct rf_info *info, struct ssh_sftp_attrs *attrs);
static int write_time(const struct timespec *time, uint32_t *seconds);
static int write_first_name(void *context, const char *name, const struct rf_info *info);

/*
 * Opens a file to change it, making it when RF_OPEN_NEW asks.
 */
int
rf_sftp_open_changing(
	struct rf_sftp_place *place,
	struct rf_call *call,
	const char *path,
	unsigned flags,
	unsigned mode,
	struct rf_info *info,
	struct rf_file **file)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	struct ssh_sftp_attrs attrs;
	struct rf_info looked;
	struct rf_file *made;
	struct rf_link *link;
	enum rf_kind kind;
	uint32_t code;
	int exists;
	int made_new;
	int error;

	/* Nothing is open yet. */
	*file = NULL;
	made_new = 0;
	if ((flags & RF_OPEN_NEW) != 0)
		made_new = 1;

	/* A file that is there is looked at first, so that a pipe or a device is never opened. */
	if (made_new == 0) {
		error = rf_sftp_backend.look(place, call, path, 1, &looked);
		if (error != 0)
			return error;

		/* A folder cannot be written as a file. */
		if (looked.kind == RF_KIND_FOLDER)
			return EISDIR;

		/* Anything but a file is not opened. */
		if (looked.kind != RF_KIND_FILE)
			return EOPNOTSUPP;
	}

	/* A link already dead sends nothing. */
	error = write_dead(place);
	if (error != 0)
		return error;

	/* Allocates first, so that no handle is opened that cannot be kept. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Opens it; a new file gets the mode asked for and must not be there. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_OPEN;
	request.path = path;
	request.flags = SSH_FXF_WRITE;
	if ((flags & RF_OPEN_READ) != 0)
		request.flags |= SSH_FXF_READ;

	/* A new file also asks for its mode. */
	if (made_new != 0) {
		request.flags |= SSH_FXF_CREAT | SSH_FXF_EXCL;
		memset(&attrs, 0, sizeof(attrs));
		attrs.flags = SSH_FILEXFER_ATTR_PERMISSIONS;
		attrs.permissions = mode & 07777U;
		request.attrs = &attrs;
		request.change = 1;
	}

	/* Sends it. */
	error = rf_sftp_request(place, call, &request, &told);
	if (error != 0) {
		free(made);
		code = told.code;

		/* A name that is taken, or a folder, fails plainly. */
		if (code == SSH_FX_FAILURE) {
			exists = write_exists(place, call, path, &kind);
			if (exists != 0 && made_new != 0)
				return EEXIST;

			/* A folder cannot be written as a file. */
			if (exists != 0 && kind == RF_KIND_FOLDER)
				return EISDIR;
		}

		/* A full or a read-only file system also fails plainly. */
		error = write_full(place, call, error);
		return error;
	}

	/* Keeps the handle in the file. */
	memcpy(made->handle, told.handle, told.handle_size);
	made->handle_size = told.handle_size;
	made->writing = 1;

	/* What the open file is now. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_FSTAT;
	request.file = made;
	error = rf_sftp_request(place, call, &request, &told);
	if (error != 0) {
		link = rf_sftp_link(place->sftp);
		rf_link_lock(link);

		rf_sftp_forget_handle(place->sftp, made->handle, made->handle_size);

		rf_link_unlock(link);
		free(made);

		/* The file was made even though the open fails. */
		if (made_new != 0)
			call->unsure = 1;

		/* Reports why the open file could not be looked at. */
		return error;
	}

	/* Keeps what the open file is. */
	rf_sftp_info(&told.attrs, &made->info);
	if (made->info.kind == RF_KIND_NONE)
		made->info.kind = RF_KIND_FILE;

	/* The connection frees it if the caller never closes it. */
	rf_sftp_keep_file(place, made);

	/* Succeeded: the caller owns the file. */
	*info = made->info;
	*file = made;
	return 0;
}

/*
 * Writes all of a range, with several WRITEs under way.
 */
int
rf_sftp_write(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	struct writing writing;
	struct write_ask *ask;
	struct rf_sftp_place *place;
	struct rf_link *link;
	int unknown;
	int error;

	/* Nothing to write asks the server nothing. */
	if (size == 0)
		return 0;

	/* A range past the last offset there is cannot be written. */
	if ((uint64_t)size > UINT64_MAX - offset)
		return EFBIG;

	/* A link already dead sends nothing. */
	place = server;
	error = write_dead(place);
	if (error != 0)
		return error;

	/* Starts with an empty ring. */
	memset(&writing, 0, sizeof(writing));
	writing.place = place;
	writing.file = file;
	writing.offset = offset;
	writing.bytes = bytes;
	writing.size = size;

	/* Sends ahead and takes the answers in the order they were sent. */
	link = rf_sftp_link(place->sftp);
	rf_link_lock(link);

	error = 0;
	for (;;) {
		/* Ends once every byte was sent and answered. */
		if (writing.count == 0 && writing.queued >= writing.size)
			break;

		/* A call that ended sends nothing more; else the ring is filled again. */
		error = rf_call_ended(call);
		if (error != 0)
			break;

		/* Sends WRITEs while the ring has a place. */
		error = write_fill(&writing, call);
		if (error != 0)
			break;

		/* The oldest WRITE is the first that may fail. */
		ask = writing.ring[writing.head];
		error = rf_sftp_ask_wait(&ask->ask, call);
		if (error != 0) {
			if (ask->message[0] != '\0')
				(void)snprintf(call->detail, sizeof(call->detail), "%s", ask->message);

			/* Ends the write at its first failure. */
			break;
		}

		/* The file is now at least this long. */
		if (file->info.size < ask->end)
			file->info.size = ask->end;

		/* The answered WRITE leaves the ring, and the line is known to work. */
		rf_sftp_ask_leave(&ask->ask);
		writing.head = (writing.head + 1U) % WRITE_AHEAD;
		writing.count--;
		rf_call_progress(call);
	}

	/* Leaves the WRITEs still under way; one not answered may have been done. */
	unknown = 0;
	while (writing.count != 0) {
		ask = writing.ring[writing.head];
		if (ask->answered == 0)
			unknown = 1;

		/* Lets go of it; its answer is thrown away. */
		rf_sftp_ask_leave(&ask->ask);
		writing.head = (writing.head + 1U) % WRITE_AHEAD;
		writing.count--;
	}

	rf_link_unlock(link);

	/* Succeeded: every byte is on the server. */
	if (error == 0)
		return 0;

	/* Some bytes may have been written without an answer. */
	if (unknown != 0)
		call->unsure = 1;

	/* A full or a read-only file system fails plainly. */
	error = write_full(place, call, error);
	return error;
}

/*
 * Cuts or stretches an open file to a size.
 */
int
rf_sftp_resize(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t size)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	struct ssh_sftp_attrs attrs;
	struct rf_sftp_place *place;
	struct rf_link *link;
	int error;

	/* Asks for the size alone. */
	place = server;
	memset(&attrs, 0, sizeof(attrs));
	attrs.flags = SSH_FILEXFER_ATTR_SIZE;
	attrs.size = size;
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_FSETSTAT;
	request.file = file;
	request.attrs = &attrs;
	request.change = 1;

	/* Sends it. */
	error = rf_sftp_request(place, call, &request, &told);
	if (error != 0) {
		error = write_full(place, call, error);
		return error;
	}

	/* Keeps the new size for the reads of this handle. */
	link = rf_sftp_link(place->sftp);
	rf_link_lock(link);

	file->info.size = size;

	rf_link_unlock(link);

	/* Succeeded: the file has that size. */
	return 0;
}

/*
 * Asks the server to put a file's bytes on its disk, when it can.
 */
int
rf_sftp_flush(
	void *server,
	struct rf_call *call,
	struct rf_file *file)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	struct rf_sftp_place *place;
	int error;

	/* A link already dead keeps nothing. */
	place = server;
	error = write_dead(place);
	if (error != 0)
		return error;

	/* Without the extension the server keeps the bytes as it will. */
	if ((place->abilities.can & RF_CAN_FLUSH) == 0)
		return 0;

	/* Sends the fsync. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_FSYNC;
	request.file = file;
	error = rf_sftp_request(place, call, &request, &told);
	if (error != 0)
		return error;

	/* Succeeded: the bytes are on the server's disk. */
	return 0;
}

/*
 * Sets the mode and the times of a name.
 */
int
rf_sftp_set(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned which,
	const struct rf_info *info)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	struct ssh_sftp_attrs attrs;
	int error;

	/* Gathers what is to be changed. */
	memset(&attrs, 0, sizeof(attrs));
	if ((which & RF_SET_MODE) != 0) {
		attrs.flags |= SSH_FILEXFER_ATTR_PERMISSIONS;
		attrs.permissions = info->mode & 07777U;
	}

	/* The times go out as one pair. */
	if ((which & (RF_SET_MODIFIED | RF_SET_ACCESSED)) != 0) {
		error = write_times(server, call, path, NULL, which, info, &attrs);
		if (error != 0)
			return error;
	}

	/* Nothing to change asks the server nothing. */
	if (attrs.flags == 0)
		return 0;

	/* Sends it all at once. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_SETSTAT;
	request.path = path;
	request.attrs = &attrs;
	request.change = 1;
	error = rf_sftp_request(server, call, &request, &told);
	if (error != 0)
		return error;

	/* Succeeded: the server has the attributes. */
	return 0;
}

/*
 * Tells what an open file is now.
 */
int
rf_sftp_look_file(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	struct rf_info *info)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	int error;

	/* Asks the handle, which stands for the file whatever its name leads to. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_FSTAT;
	request.file = file;
	error = rf_sftp_request(server, call, &request, &told);
	if (error != 0)
		return error;

	/* A server that tells no permissions leaves the kind the open found. */
	rf_sftp_info(&told.attrs, info);
	if (info->kind == RF_KIND_NONE)
		info->kind = file->info.kind;

	/* Succeeded: what the open file is now. */
	return 0;
}

/*
 * Sets the attributes of an open file.
 */
int
rf_sftp_set_file(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	unsigned which,
	const struct rf_info *info)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	struct ssh_sftp_attrs attrs;
	int error;

	/* Gathers what is to be changed. */
	memset(&attrs, 0, sizeof(attrs));
	if ((which & RF_SET_MODE) != 0) {
		attrs.flags |= SSH_FILEXFER_ATTR_PERMISSIONS;
		attrs.permissions = info->mode & 07777U;
	}

	/* The times go out as one pair. */
	if ((which & (RF_SET_MODIFIED | RF_SET_ACCESSED)) != 0) {
		error = write_times(server, call, NULL, file, which, info, &attrs);
		if (error != 0)
			return error;
	}

	/* Nothing to change asks the server nothing. */
	if (attrs.flags == 0)
		return 0;

	/* Sends it all at once to the handle. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_FSETSTAT;
	request.file = file;
	request.attrs = &attrs;
	request.change = 1;
	error = rf_sftp_request(server, call, &request, &told);
	if (error != 0)
		return error;

	/* Succeeded: the open file has the attributes. */
	return 0;
}

/*
 * Makes a folder.
 */
int
rf_sftp_make_folder(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned mode)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	struct ssh_sftp_attrs attrs;
	enum rf_kind kind;
	int exists;
	int error;

	/* Asks for the folder with its mode. */
	memset(&attrs, 0, sizeof(attrs));
	attrs.flags = SSH_FILEXFER_ATTR_PERMISSIONS;
	attrs.permissions = mode & 07777U;
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_MKDIR;
	request.path = path;
	request.attrs = &attrs;
	request.change = 1;

	/* Sends it. */
	error = rf_sftp_request(server, call, &request, &told);
	if (error == 0)
		return 0;

	/* A name that is taken fails plainly. */
	if (told.code == SSH_FX_FAILURE) {
		exists = write_exists(server, call, path, &kind);
		if (exists != 0)
			return EEXIST;
	}

	/* A full or a read-only file system also fails plainly. */
	error = write_full(server, call, error);
	return error;
}

/*
 * Removes a file, or a link itself.
 */
int
rf_sftp_remove_file(
	void *server,
	struct rf_call *call,
	const char *path)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	enum rf_kind kind;
	int exists;
	int error;

	/* Asks the server to remove it. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_REMOVE;
	request.path = path;
	request.change = 1;
	error = rf_sftp_request(server, call, &request, &told);
	if (error == 0)
		return 0;

	/* A refusal other than "no such file" may be a folder. */
	if (told.code != SSH_FX_OK && told.code != SSH_FX_NO_SUCH_FILE) {
		exists = write_exists(server, call, path, &kind);
		if (exists != 0 && kind == RF_KIND_FOLDER)
			return EISDIR;
	}

	/* Reports why it could not be removed. */
	return error;
}

/*
 * Removes an empty folder.
 */
int
rf_sftp_remove_folder(
	void *server,
	struct rf_call *call,
	const char *path)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	struct first_name first;
	struct rf_call probe;
	enum rf_kind kind;
	int exists;
	int error;

	/* Asks the server to remove it. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_RMDIR;
	request.path = path;
	request.change = 1;
	error = rf_sftp_request(server, call, &request, &told);
	if (error == 0)
		return 0;

	/* Only these two answers can mean something else. */
	if (told.code != SSH_FX_NO_SUCH_FILE && told.code != SSH_FX_FAILURE)
		return error;

	/* A name that is not there stays as it was answered. */
	exists = write_exists(server, call, path, &kind);
	if (exists == 0)
		return error;

	/* A file, or a link, is not a folder. */
	if (kind != RF_KIND_FOLDER)
		return ENOTDIR;

	/* Looks for one name in it, with a call of its own so that the first answer's words stay. */
	probe = *call;
	first.found = 0;
	(void)rf_sftp_backend.list(server, &probe, path, write_first_name, &first);
	if (first.found != 0)
		return ENOTEMPTY;

	/* Reports why it could not be removed. */
	return error;
}

/*
 * Renames, replacing the name there only when asked and the server can.
 */
int
rf_sftp_rename(
	void *server,
	struct rf_call *call,
	const char *from,
	const char *to,
	unsigned flags)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	struct rf_sftp_place *place;
	struct rf_info looked;
	enum rf_kind kind;
	int replace;
	int exists;
	int error;

	/* Replacing needs the extension that does it in one step. */
	place = server;
	replace = 0;
	if ((flags & RF_RENAME_REPLACE) != 0)
		replace = 1;

	/* A server without it cannot replace; a dead link says so first. */
	if (replace != 0 && (place->abilities.can & RF_CAN_REPLACE) == 0) {
		error = write_dead(place);
		if (error != 0)
			return error;

		/* Reports that the server cannot. */
		return EOPNOTSUPP;
	}

	/*
	 * A rename that must not replace looks at the target first: a server that
	 * takes a name that is there over would destroy what it holds.  Version 3
	 * has no request that does both in one step, so another client can still
	 * make the name between the look and the rename.
	 */
	if (replace == 0) {
		error = write_dead(place);
		if (error != 0)
			return error;

		/* The name itself, so that a link is there even when it leads nowhere. */
		error = rf_sftp_backend.look(place, call, to, 0, &looked);

		/* A name that is there is kept. */
		if (error == 0)
			return EEXIST;

		/* A target that cannot be looked at is not renamed onto either. */
		if (error != ENOENT)
			return error;

		/* The server's words of a name that is not there are not an error's. */
		call->detail[0] = '\0';
	}

	/* Sends the rename that fits. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_RENAME;
	if (replace != 0)
		request.kind = RF_SFTP_POSIX_RENAME;

	/* Names them. */
	request.path = from;
	request.to = to;
	request.change = 1;
	error = rf_sftp_request(place, call, &request, &told);
	if (error == 0)
		return 0;

	/* A name that is taken fails plainly. */
	if (replace == 0 && told.code == SSH_FX_FAILURE) {
		exists = write_exists(place, call, to, &kind);
		if (exists != 0)
			return EEXIST;
	}

	/* A full or a read-only file system also fails plainly. */
	error = write_full(place, call, error);
	return error;
}

/* Tells ENOTCONN once the connection has ended, so that nothing is queued on it. */
static int
write_dead(
	struct rf_sftp_place *place)
{
	int state;

	/* The session keeps the reason; the caller only needs to know it ended. */
	state = rf_sftp_state(place->sftp);
	if (state != 0)
		return ENOTCONN;

	/* Succeeded: the connection works. */
	return 0;
}

/*
 * Queues the WRITEs of a range while the ring has a place.  A write with none
 * under way waits for room; one with some leaves places to other callers.
 */
static int
write_fill(
	struct writing *writing,
	struct rf_call *call)
{
	struct write_ask *ask;
	size_t length;
	unsigned room;
	int error;

	/* Sends the next pieces. */
	while (writing->count < WRITE_AHEAD && writing->queued < writing->size) {
		if (writing->count == 0) {
			error = rf_sftp_room(writing->place->sftp, call);
			if (error != 0)
				return error;
		} else {
			room = sftp_client_room(rf_sftp_client(writing->place->sftp));
			if (room <= WRITE_ROOM_LEFT)
				break;
		}

		/* A piece is the server's size, or what is left. */
		length = writing->place->write_size;
		if (writing->size - writing->queued < length)
			length = writing->size - writing->queued;

		/* Sends the WRITE for it. */
		error = write_queue(writing, length, &ask);
		if (error != 0)
			return error;

		/* Puts it at the tail of the ring. */
		writing->ring[(writing->head + writing->count) % WRITE_AHEAD] = ask;
		writing->count++;
		writing->queued += length;
	}

	/* Succeeded: at least one is under way. */
	return 0;
}

/* Queues one WRITE of the next bytes. */
static int
write_queue(
	struct writing *writing,
	size_t length,
	struct write_ask **ask)
{
	struct rf_sftp_ask *base;
	struct write_ask *made;
	struct rf_sftp *sftp;
	uint64_t at;
	int error;

	/* The session allocates the whole struct. */
	sftp = writing->place->sftp;
	error = rf_sftp_ask_new(sftp, sizeof(*made), write_reply, &base);
	if (error != 0)
		return error;

	/* Keeps where the piece ends. */
	made = (struct write_ask *)base;
	at = writing->offset + writing->queued;
	made->end = at + length;

	/* Queues it on the file's handle; the client copies the bytes. */
	error = sftp_client_write(rf_sftp_client(sftp), writing->file->handle, writing->file->handle_size, at, writing->bytes + writing->queued, length, &base->id);
	if (error != 0) {
		rf_sftp_ask_leave(base);
		return error;
	}

	/* Sends it off. */
	rf_sftp_ask_queued(base);

	/* Succeeded: it is under way. */
	*ask = made;
	return 0;
}

/* Keeps what a WRITE's status told, on the link's thread. */
static int
write_reply(
	struct rf_sftp_ask *base,
	const struct sftp_client_reply *reply)
{
	struct write_ask *ask;
	int error;

	/* Nobody reads what nobody waits for. */
	ask = (struct write_ask *)base;
	if (base->left != 0)
		return 0;

	/* An answer that could not be read leaves what happened unknown. */
	if (reply->error != 0)
		return EIO;

	/* Only a status answers. */
	if (reply->type != SSH_FXP_STATUS)
		return EIO;

	/* Keeps the server's words. */
	ask->answered = 1;
	rf_sftp_message(reply, ask->message, sizeof(ask->message));
	error = rf_sftp_status(reply->code);
	if (error != 0)
		return error;

	/* Succeeded: the piece is written. */
	return 0;
}

/*
 * Tells a plain failure apart from a read-only or a full file system, with a
 * call of its own so that the server's words stay.
 */
static int
write_full(
	struct rf_sftp_place *place,
	struct rf_call *call,
	int error)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	struct rf_call probe;
	int looked;

	/* Only a plain failure is looked into, and only when the server tells the space. */
	if (error != EIO)
		return error;

	/* A server without the extension tells no space. */
	if ((place->abilities.can & RF_CAN_SPACE) == 0)
		return error;

	/* Asks the space of the top. */
	probe = *call;
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_STATVFS;
	request.path = "";
	looked = rf_sftp_request(place, &probe, &request, &told);
	if (looked != 0)
		return error;

	/* A read-only file system. */
	if ((told.space.flags & WRITE_STATVFS_RDONLY) != 0)
		return EROFS;

	/* No block left, or no file left where files are counted. */
	if (told.space.blocks_available == 0)
		return ENOSPC;

	/* A file system that counts its files may have none left. */
	if (told.space.files != 0 && told.space.files_available == 0)
		return ENOSPC;

	/* Reports the failure as it was. */
	return error;
}

/* Tells whether a name is there, and what it is itself; a look that fails says it is not. */
static int
write_exists(
	struct rf_sftp_place *place,
	struct rf_call *call,
	const char *path,
	enum rf_kind *kind)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	struct rf_info info;
	struct rf_call probe;
	int looked;

	/* Looks with a call of its own, so that the first answer's words stay. */
	*kind = RF_KIND_NONE;
	probe = *call;
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_LSTAT;
	request.path = path;
	looked = rf_sftp_request(place, &probe, &request, &told);
	if (looked != 0)
		return 0;

	/* Keeps what it is. */
	rf_sftp_info(&told.attrs, &info);
	*kind = info.kind;

	/* Succeeded: it is there. */
	return 1;
}

/*
 * Puts the two times of a change into attrs, taking the one not given from
 * the server, as version 3 sends them only as a pair: from the open file when
 * file is given, else from the name at path.
 */
static int
write_times(
	struct rf_sftp_place *place,
	struct rf_call *call,
	const char *path,
	struct rf_file *file,
	unsigned which,
	const struct rf_info *info,
	struct ssh_sftp_attrs *attrs)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	uint32_t accessed;
	uint32_t modified;
	int error;

	/* The times given must be ones the protocol can carry. */
	accessed = 0;
	modified = 0;
	if ((which & RF_SET_ACCESSED) != 0) {
		error = write_time(&info->accessed, &accessed);
		if (error != 0)
			return error;
	}

	/* The same for the modification time. */
	if ((which & RF_SET_MODIFIED) != 0) {
		error = write_time(&info->modified, &modified);
		if (error != 0)
			return error;
	}

	/* The time not given is the one the file has. */
	if ((which & (RF_SET_ACCESSED | RF_SET_MODIFIED)) != (RF_SET_ACCESSED | RF_SET_MODIFIED)) {
		memset(&request, 0, sizeof(request));
		request.kind = RF_SFTP_STAT;
		request.path = path;
		if (file != NULL) {
			request.kind = RF_SFTP_FSTAT;
			request.file = file;
		}

		/* Asks for the times the file has. */
		error = rf_sftp_request(place, call, &request, &told);
		if (error != 0)
			return error;

		/* A server that does not tell the times cannot keep one of them. */
		if ((told.attrs.flags & SSH_FILEXFER_ATTR_ACMODTIME) == 0)
			return EOPNOTSUPP;

		/* Fills the one not given. */
		if ((which & RF_SET_ACCESSED) == 0)
			accessed = told.attrs.atime;

		/* The same for the modification time. */
		if ((which & RF_SET_MODIFIED) == 0)
			modified = told.attrs.mtime;
	}

	/* Puts the pair in. */
	attrs->flags |= SSH_FILEXFER_ATTR_ACMODTIME;
	attrs->atime = accessed;
	attrs->mtime = modified;

	/* Succeeded: both are set. */
	return 0;
}

/* Cuts a time to the whole seconds version 3 carries. */
static int
write_time(
	const struct timespec *time,
	uint32_t *seconds)
{
	/* Before 1970 or past the 32 bits cannot be said. */
	if (time->tv_sec < 0)
		return EINVAL;

	/* Past the 32 bits cannot be said either. */
	if ((uint64_t)time->tv_sec > WRITE_TIME_MOST)
		return EINVAL;

	/* Succeeded: the seconds. */
	*seconds = (uint32_t)time->tv_sec;
	return 0;
}

/* Notes that a folder has a name, and ends the list there. */
static int
write_first_name(
	void *context,
	const char *name,
	const struct rf_info *info)
{
	struct first_name *first;

	/* One name is enough. */
	(void)name;
	(void)info;
	first = context;
	first->found = 1;

	/* Succeeded: the list stops here. */
	return ECANCELED;
}

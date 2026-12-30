/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the SFTP backend (backend.h) on a signed-in session
 * (sftp-connect.h).  The server is the struct rf_sftp_place itself.
 *
 * A list and a read keep several requests under way: a list reads two replies
 * before it keeps eight READDIRs going, so that a small folder costs nothing
 * more and a big one does not wait for each round trip; a read keeps up to 32
 * READs and gives their bytes in the order they were asked.  Names and bytes
 * are given to the caller with no lock held.
 *
 * The functions that change the server answer EOPNOTSUPP.
 */

#include "userland/desktop/remotefiles/sftp.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "userland/desktop/remotefiles/sftp-connect.h"
#include "userland/desktop/remotefiles/sftp-request.h"

/* The port of SSH. */
#define SFTP_PORT		22U

/* The READDIRs queued before the folder is known to be big, and the number kept under way after. */
#define SFTP_LIST_FIRST		2U
#define SFTP_LIST_KEPT		8U

/* The most READs one read keeps under way. */
#define SFTP_READ_AHEAD		32U

/* The places left to other callers before another request is added to a list or a read that has one. */
#define SFTP_ROOM_LEFT		8U

/* The longest words kept of a status, with their NUL: the size of call->detail. */
#define SFTP_MESSAGE_MAX	256U

/* One name of one READDIR reply. */
struct sftp_name {
	char *name;
	struct rf_info info;
};

/* One READDIR under way; its names are copied by the reply and freed with it. */
struct sftp_list_ask {
	struct rf_sftp_ask ask;
	int ended;			/* the server said there are no more names */
	struct sftp_name *names;
	size_t count;
	char message[SFTP_MESSAGE_MAX];
};

/* One READ under way; bytes is behind the struct, length of them. */
struct sftp_read_ask {
	struct rf_sftp_ask ask;
	uint64_t offset;
	uint32_t length;		/* asked for */
	uint32_t got;			/* received */
	int ended;			/* the server said the file ends at offset or before */
	uint8_t *bytes;
	char message[SFTP_MESSAGE_MAX];
};

/*
 * What one read carries: the ring of READs under way, head first, and the
 * range asked for.  Used by one thread with the link's lock held.
 */
struct sftp_reading {
	struct rf_sftp_place *place;
	const struct rf_file *file;
	struct sftp_read_ask *ring[SFTP_READ_AHEAD];
	unsigned head;
	unsigned count;
	uint64_t start;			/* of the range asked for */
	uint64_t next;			/* the first byte not asked for yet */
	uint64_t stop;			/* one past the range */
};

static int sftp_open_server(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, void **server);
static void sftp_stop_server(void *server);
static void sftp_close_server(void *server);
static int sftp_state_server(void *server);
static void sftp_server_abilities(void *server, struct rf_abilities *abilities);
static int sftp_list(void *server, struct rf_call *call, const char *path, int (*each)(void *context, const char *name, const struct rf_info *info), void *context);
static int sftp_look(void *server, struct rf_call *call, const char *path, int follow, struct rf_info *info);
static int sftp_read_link(void *server, struct rf_call *call, const char *path, char *target, size_t size);
static int sftp_open_file(void *server, struct rf_call *call, const char *path, unsigned flags, unsigned mode, struct rf_info *info, struct rf_file **file);
static int sftp_read(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, uint64_t length, int (*sink)(void *context, uint64_t offset, const void *bytes, size_t size), void *context, uint64_t *end);
static int sftp_write(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, const void *bytes, size_t size);
static int sftp_resize(void *server, struct rf_call *call, struct rf_file *file, uint64_t size);
static int sftp_flush(void *server, struct rf_call *call, struct rf_file *file);
static int sftp_close_file(void *server, struct rf_call *call, struct rf_file *file, struct rf_info *info);
static int sftp_set(void *server, struct rf_call *call, const char *path, unsigned which, const struct rf_info *info);
static int sftp_make_folder(void *server, struct rf_call *call, const char *path, unsigned mode);
static int sftp_remove_file(void *server, struct rf_call *call, const char *path);
static int sftp_remove_folder(void *server, struct rf_call *call, const char *path);
static int sftp_rename(void *server, struct rf_call *call, const char *from, const char *to, unsigned flags);
static int sftp_space(void *server, struct rf_call *call, uint64_t *total, uint64_t *left);

/* The SFTP protocol's table; a constant that lives as long as the program. */
const struct rf_backend rf_sftp_backend = {
	"sftp",
	"SFTP",
	SFTP_PORT,
	RF_FIELD_USER | RF_FIELD_PASSWORD | RF_FIELD_FOLDER | RF_FIELD_KEY_FILE | RF_FIELD_PORT,
	sftp_open_server,
	sftp_stop_server,
	sftp_close_server,
	sftp_state_server,
	sftp_server_abilities,
	NULL,
	sftp_list,
	sftp_look,
	sftp_read_link,
	sftp_open_file,
	sftp_read,
	sftp_write,
	sftp_resize,
	sftp_flush,
	sftp_close_file,
	sftp_set,
	sftp_make_folder,
	sftp_remove_file,
	sftp_remove_folder,
	sftp_rename,
	sftp_space
};

static int sftp_open_changing(struct rf_sftp_place *place, struct rf_call *call, const char *path, unsigned flags, unsigned mode, struct rf_info *info, struct rf_file **file);
static int sftp_open_reading(struct rf_sftp_place *place, struct rf_call *call, const char *path, struct rf_info *info, struct rf_file **file);
static int sftp_list_refused(struct rf_sftp_place *place, struct rf_call *call, const char *path, int refused, uint32_t code);
static int sftp_list_names(struct rf_sftp_place *place, struct rf_call *call, const struct rf_sftp_told *folder, int (*each)(void *context, const char *name, const struct rf_info *info), void *context);
static int sftp_list_queue(struct rf_sftp_place *place, const struct rf_sftp_told *folder, struct sftp_list_ask **ask);
static int sftp_list_reply(struct rf_sftp_ask *base, const struct sftp_client_reply *reply);
static int sftp_list_copy(struct sftp_list_ask *ask, const struct sftp_client_reply *reply);
static void sftp_list_release(struct rf_sftp_ask *base);
static int sftp_read_fill(struct sftp_reading *reading, struct rf_call *call);
static int sftp_read_queue(struct sftp_reading *reading, uint64_t offset, uint32_t length, struct sftp_read_ask **ask);
static int sftp_read_reply(struct rf_sftp_ask *base, const struct sftp_client_reply *reply);
static uint64_t sftp_end_position(const struct sftp_reading *reading, uint64_t position);
static uint64_t sftp_bytes(uint64_t blocks, uint64_t block_size);

/* Connects and signs in. */
static int
sftp_open_server(
	const struct rf_target *target,
	const struct rf_asker *asker,
	struct rf_call *call,
	void **server)
{
	struct rf_sftp_place *place;
	int error;

	/* The place is the server object. */
	*server = NULL;
	error = rf_sftp_connect(target, asker, call, &place);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns it. */
	*server = place;
	return 0;
}

/* Makes every call under way return. */
static void
sftp_stop_server(
	void *server)
{
	struct rf_sftp_place *place;

	/* The session wakes whoever waits. */
	place = server;
	rf_sftp_stop(place->sftp);
}

/* Ends the connection. */
static void
sftp_close_server(
	void *server)
{
	/* No call is under way. */
	rf_sftp_disconnect(server);
}

/* Tells why the connection ended, 0 while it works. */
static int
sftp_state_server(
	void *server)
{
	struct rf_sftp_place *place;
	int state;

	/* The session keeps the reason. */
	place = server;
	state = rf_sftp_state(place->sftp);

	/* Succeeded: 0 or why it ended. */
	return state;
}

/* Gives what the server can do, as the sign-in found it. */
static void
sftp_server_abilities(
	void *server,
	struct rf_abilities *abilities)
{
	const struct rf_sftp_place *place;

	/* The place holds them. */
	place = server;
	*abilities = place->abilities;
}

/* Tells each name of a folder. */
static int
sftp_list(
	void *server,
	struct rf_call *call,
	const char *path,
	int (*each)(void *context, const char *name, const struct rf_info *info),
	void *context)
{
	struct rf_sftp_place *place;
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	struct rf_link *link;
	int error;

	/* Opens the folder. */
	place = server;
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_OPENDIR;
	request.path = path;
	error = rf_sftp_request(place, call, &request, &told);
	if (error != 0) {
		error = sftp_list_refused(place, call, path, error, told.code);
		return error;
	}

	/* Reads its names, then lets the handle go without waiting. */
	link = rf_sftp_link(place->sftp);
	rf_link_lock(link);

	error = sftp_list_names(place, call, &told, each, context);
	rf_sftp_forget_handle(place->sftp, told.handle, told.handle_size);

	rf_link_unlock(link);

	/* Reports why the list is not whole. */
	if (error != 0)
		return error;

	/* Succeeded: every name was told. */
	return 0;
}

/* Tells what a name is, itself or what a link leads to. */
static int
sftp_look(
	void *server,
	struct rf_call *call,
	const char *path,
	int follow,
	struct rf_info *info)
{
	struct rf_sftp_place *place;
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	struct rf_sftp_told link_told;
	struct rf_info link_info;
	struct rf_call probe;
	int error;
	int looked;

	/* Asks the name itself, or what it leads to. */
	place = server;
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_LSTAT;
	if (follow != 0)
		request.kind = RF_SFTP_STAT;

	/* Sends it and waits for the attributes. */
	request.path = path;
	error = rf_sftp_request(place, call, &request, &told);

	/* A link that leads nowhere is told apart by looking at the name itself. */
	if (error != 0 && follow != 0 && (told.code == SSH_FX_FAILURE || told.code == SSH_FX_NO_SUCH_FILE)) {
		probe = *call;
		request.kind = RF_SFTP_LSTAT;
		looked = rf_sftp_request(place, &probe, &request, &link_told);
		if (looked == 0) {
			rf_sftp_info(&link_told.attrs, &link_info);
			if (link_info.kind == RF_KIND_LINK && told.code == SSH_FX_FAILURE)
				error = ELOOP;
		}
	}

	/* Reports why the name could not be looked at. */
	if (error != 0)
		return error;

	/* A server that tells no permissions says only that the top is a folder. */
	rf_sftp_info(&told.attrs, info);
	if (info->kind == RF_KIND_NONE && path[0] == '\0') {
		info->kind = RF_KIND_FOLDER;
	} else if (info->kind == RF_KIND_NONE) {
		info->kind = RF_KIND_OTHER;
	}

	/* Succeeded: info is filled. */
	return 0;
}

/* Tells where a link points. */
static int
sftp_read_link(
	void *server,
	struct rf_call *call,
	const char *path,
	char *target,
	size_t size)
{
	struct rf_sftp_place *place;
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	size_t length;
	int error;

	/* Asks the server for the link's text. */
	place = server;
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_READLINK;
	request.path = path;
	error = rf_sftp_request(place, call, &request, &told);
	if (error != 0)
		return error;

	/* The text and its NUL must fit. */
	length = strlen(told.text);
	if (length >= size)
		return ENAMETOOLONG;

	/* Gives the text to the caller. */
	memcpy(target, told.text, length + 1U);

	/* Succeeded: the text. */
	return 0;
}

/* Opens a file. */
static int
sftp_open_file(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned flags,
	unsigned mode,
	struct rf_info *info,
	struct rf_file **file)
{
	int error;

	/* Nothing is open yet. */
	*file = NULL;

	/* Writing and making are apart from reading. */
	if ((flags & (RF_OPEN_WRITE | RF_OPEN_NEW)) != 0) {
		error = sftp_open_changing(server, call, path, flags, mode, info, file);
		return error;
	}

	/* Opens to read. */
	error = sftp_open_reading(server, call, path, info, file);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the file. */
	return 0;
}

/* Gives a range of a file to sink, with several READs under way. */
static int
sftp_read(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t offset,
	uint64_t length,
	int (*sink)(void *context, uint64_t offset, const void *bytes, size_t size),
	void *context,
	uint64_t *end)
{
	struct sftp_reading reading;
	struct sftp_read_ask *ask;
	struct sftp_read_ask *rest;
	struct rf_sftp_place *place;
	struct rf_link *link;
	uint64_t position;
	uint32_t missing;
	int error;

	/* An empty range asks the server nothing. */
	if (length == 0)
		return 0;

	/* The range, cut at the last offset there is. */
	place = server;
	memset(&reading, 0, sizeof(reading));
	reading.place = place;
	reading.file = file;
	reading.start = offset;
	reading.next = offset;
	reading.stop = UINT64_MAX;
	if (length <= UINT64_MAX - offset)
		reading.stop = offset + length;

	/* Asks ahead and gives the answers in the order they were asked. */
	link = rf_sftp_link(place->sftp);
	rf_link_lock(link);

	error = 0;
	for (;;) {
		/* Ends once every piece was asked for and given. */
		if (reading.count == 0 && reading.next >= reading.stop)
			break;

		/* A call that ended sends nothing more; else the ring is filled again. */
		error = rf_call_ended(call);
		if (error != 0)
			break;

		/* Sends READs while the ring has a place. */
		error = sftp_read_fill(&reading, call);
		if (error != 0)
			break;

		/* The oldest READ is the next part of the range. */
		ask = reading.ring[reading.head];
		error = rf_sftp_ask_wait(&ask->ask, call);
		if (error != 0) {
			if (ask->message[0] != '\0')
				(void)snprintf(call->detail, sizeof(call->detail), "%s", ask->message);

			/* Ends the read on a READ that failed. */
			break;
		}

		/* The answered READ leaves the ring. */
		reading.head = (reading.head + 1U) % SFTP_READ_AHEAD;
		reading.count--;

		/* The server said the file ends here, or gave nothing where it ends. */
		if (ask->ended != 0 || (ask->got == 0 && ask->offset == file->info.size)) {
			*end = sftp_end_position(&reading, ask->offset);
			rf_sftp_ask_leave(&ask->ask);
			break;
		}

		/* Nothing given anywhere else fails: asking again would not end. */
		if (ask->got == 0) {
			rf_sftp_ask_leave(&ask->ask);
			error = EIO;
			break;
		}

		/* The bytes go to the caller with no lock held; the ask is this thread's alone. */
		position = ask->offset + ask->got;
		rf_link_unlock(link);

		/* Tells that the server is answering, and hands over the bytes. */
		rf_call_progress(call);
		error = sink(context, ask->offset, ask->bytes, ask->got);

		/* Takes the lock again for the ring. */
		rf_link_lock(link);

		if (error != 0 || ask->got == ask->length) {
			rf_sftp_ask_leave(&ask->ask);
			if (error != 0)
				break;

			/* The whole piece was given: the next one follows. */
			continue;
		}

		/* A short answer at the size the open told is the end of the file. */
		if (position == file->info.size) {
			*end = position;
			rf_sftp_ask_leave(&ask->ask);
			break;
		}

		/* A server may cut an answer: the rest is asked first. */
		missing = ask->length - ask->got;
		rf_sftp_ask_leave(&ask->ask);
		error = rf_sftp_room(place->sftp, call);
		if (error == 0)
			error = sftp_read_queue(&reading, position, missing, &rest);

		/* Ends the read when the rest could not be asked for. */
		if (error != 0)
			break;

		/* Puts the rest at the head of the ring, so that it is given next. */
		reading.head = (reading.head + SFTP_READ_AHEAD - 1U) % SFTP_READ_AHEAD;
		reading.ring[reading.head] = rest;
		reading.count++;
	}

	/* Leaves the READs still under way; their answers are thrown away. */
	while (reading.count != 0) {
		rf_sftp_ask_leave(&reading.ring[reading.head]->ask);
		reading.head = (reading.head + 1U) % SFTP_READ_AHEAD;
		reading.count--;
	}

	rf_link_unlock(link);

	/* Reports why the range is not all there. */
	if (error != 0)
		return error;

	/* Succeeded: every byte up to the end was given. */
	return 0;
}

/* Writing is not offered. */
static int
sftp_write(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	/* Nothing is sent. */
	(void)server;
	(void)call;
	(void)file;
	(void)offset;
	(void)bytes;
	(void)size;

	/* Reports that this server does not offer it. */
	return EOPNOTSUPP;
}

/* Resizing is not offered. */
static int
sftp_resize(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t size)
{
	/* Nothing is sent. */
	(void)server;
	(void)call;
	(void)file;
	(void)size;

	/* Reports that this server does not offer it. */
	return EOPNOTSUPP;
}

/* Flushing is not offered. */
static int
sftp_flush(
	void *server,
	struct rf_call *call,
	struct rf_file *file)
{
	/* Nothing is sent. */
	(void)server;
	(void)call;
	(void)file;

	/* Reports that this server does not offer it. */
	return EOPNOTSUPP;
}

/* Closes a file and tells what it is after. */
static int
sftp_close_file(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	struct rf_info *info)
{
	struct rf_sftp_told told;
	struct rf_info after;
	int told_attrs;
	int writing;
	int error;

	/* What the open told stands when the server says no more. */
	*info = file->info;

	/* Asks the attributes and closes in one round trip. */
	error = rf_sftp_finish_file(server, call, file, &told, &told_attrs);
	if (told_attrs != 0) {
		rf_sftp_info(&told.attrs, &after);
		if (after.kind == RF_KIND_NONE)
			after.kind = file->info.kind;

		/* Gives what the file is now. */
		*info = after;
	}

	/* The file is gone whatever the answer was. */
	writing = file->writing;
	free(file);

	/* Only a file that was changed reports a failed close, which may tell of lost bytes. */
	if (writing == 0 || error == 0)
		return 0;

	/* A close nobody answered may have been done. */
	if (error == ENOTCONN || error == ETIMEDOUT || error == ECANCELED)
		call->unsure = 1;

	/* Reports why the changes may not be on the server. */
	return error;
}

/* Changing attributes is not offered. */
static int
sftp_set(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned which,
	const struct rf_info *info)
{
	/* Nothing is sent. */
	(void)server;
	(void)call;
	(void)path;
	(void)which;
	(void)info;

	/* Reports that this server does not offer it. */
	return EOPNOTSUPP;
}

/* Making a folder is not offered. */
static int
sftp_make_folder(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned mode)
{
	/* Nothing is sent. */
	(void)server;
	(void)call;
	(void)path;
	(void)mode;

	/* Reports that this server does not offer it. */
	return EOPNOTSUPP;
}

/* Removing a file is not offered. */
static int
sftp_remove_file(
	void *server,
	struct rf_call *call,
	const char *path)
{
	/* Nothing is sent. */
	(void)server;
	(void)call;
	(void)path;

	/* Reports that this server does not offer it. */
	return EOPNOTSUPP;
}

/* Removing a folder is not offered. */
static int
sftp_remove_folder(
	void *server,
	struct rf_call *call,
	const char *path)
{
	/* Nothing is sent. */
	(void)server;
	(void)call;
	(void)path;

	/* Reports that this server does not offer it. */
	return EOPNOTSUPP;
}

/* Renaming is not offered. */
static int
sftp_rename(
	void *server,
	struct rf_call *call,
	const char *from,
	const char *to,
	unsigned flags)
{
	/* Nothing is sent. */
	(void)server;
	(void)call;
	(void)from;
	(void)to;
	(void)flags;

	/* Reports that this server does not offer it. */
	return EOPNOTSUPP;
}

/* Tells the space of the file system the top is on. */
static int
sftp_space(
	void *server,
	struct rf_call *call,
	uint64_t *total,
	uint64_t *left)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	uint64_t unit;
	int error;

	/* Asks the server's statvfs extension of the top. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_STATVFS;
	request.path = "";
	error = rf_sftp_request(server, call, &request, &told);
	if (error != 0)
		return error;

	/* The counts are of fragments, or of blocks when no fragment size is told. */
	unit = told.space.fragment_size;
	if (unit == 0)
		unit = told.space.block_size;

	/* Turns the counts into bytes. */
	*total = sftp_bytes(told.space.blocks, unit);
	*left = sftp_bytes(told.space.blocks_available, unit);

	/* Succeeded: the space. */
	return 0;
}

/* Writing and making a file are not offered. */
static int
sftp_open_changing(
	struct rf_sftp_place *place,
	struct rf_call *call,
	const char *path,
	unsigned flags,
	unsigned mode,
	struct rf_info *info,
	struct rf_file **file)
{
	/* Nothing is sent. */
	(void)place;
	(void)call;
	(void)path;
	(void)flags;
	(void)mode;
	(void)info;
	(void)file;

	/* Reports that this server does not offer it. */
	return EOPNOTSUPP;
}

/* Opens a file to read; only a file, so that a pipe or a device cannot stop the server. */
static int
sftp_open_reading(
	struct rf_sftp_place *place,
	struct rf_call *call,
	const char *path,
	struct rf_info *info,
	struct rf_file **file)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	struct rf_info looked;
	struct rf_file *made;
	struct rf_link *link;
	int error;

	/* What the name leads to decides before any open. */
	error = sftp_look(place, call, path, 1, &looked);
	if (error != 0)
		return error;

	/* A folder cannot be read as a file. */
	if (looked.kind == RF_KIND_FOLDER)
		return EISDIR;

	/* Anything but a file is not opened. */
	if (looked.kind != RF_KIND_FILE)
		return EOPNOTSUPP;

	/* Allocates first, so that no handle is opened that cannot be kept. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Opens it. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_OPEN;
	request.path = path;
	request.flags = SSH_FXF_READ;
	error = rf_sftp_request(place, call, &request, &told);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Keeps the handle in the file. */
	memcpy(made->handle, told.handle, told.handle_size);
	made->handle_size = told.handle_size;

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
		return error;
	}

	/* Keeps what the open file is. */
	rf_sftp_info(&told.attrs, &made->info);
	if (made->info.kind == RF_KIND_NONE)
		made->info.kind = looked.kind;

	/* Succeeded: the caller owns the file. */
	*info = made->info;
	*file = made;
	return 0;
}

/* Tells why a folder could not be opened: a name that is not a folder is ENOTDIR. */
static int
sftp_list_refused(
	struct rf_sftp_place *place,
	struct rf_call *call,
	const char *path,
	int refused,
	uint32_t code)
{
	struct rf_sftp_request request;
	struct rf_sftp_told told;
	struct rf_info info;
	struct rf_call probe;
	int looked;

	/* Servers answer "no such file" or a failure for a file. */
	if (code != SSH_FX_NO_SUCH_FILE && code != SSH_FX_FAILURE)
		return refused;

	/* Looks with a call of its own, so that the first answer's words stay. */
	probe = *call;
	memset(&request, 0, sizeof(request));
	request.kind = RF_SFTP_STAT;
	request.path = path;
	looked = rf_sftp_request(place, &probe, &request, &told);
	if (looked != 0)
		return refused;

	/* Sees what the name leads to. */
	rf_sftp_info(&told.attrs, &info);
	if (info.kind == RF_KIND_NONE || info.kind == RF_KIND_FOLDER)
		return refused;

	/* Succeeded: it is there and is not a folder. */
	return ENOTDIR;
}

/* Reads the names of an open folder; the link's lock is held, and let go around each. */
static int
sftp_list_names(
	struct rf_sftp_place *place,
	struct rf_call *call,
	const struct rf_sftp_told *folder,
	int (*each)(void *context, const char *name, const struct rf_info *info),
	void *context)
{
	struct sftp_list_ask *ring[SFTP_LIST_KEPT];
	struct sftp_list_ask *ask;
	struct rf_link *link;
	struct sftp_client *client;
	unsigned head;
	unsigned count;
	unsigned answered;
	unsigned wanted;
	unsigned room;
	size_t index;
	int error;

	/* Nothing is under way yet. */
	link = rf_sftp_link(place->sftp);
	client = rf_sftp_client(place->sftp);
	head = 0;
	count = 0;
	answered = 0;
	error = 0;

	/* Takes a reply, then keeps READDIRs under way once the folder proves big. */
	for (;;) {
		/* A call that ended sends nothing more. */
		error = rf_call_ended(call);
		if (error != 0)
			break;

		/* Two questions first; more only after the second brought names. */
		wanted = SFTP_LIST_KEPT;
		if (answered == 0) {
			wanted = SFTP_LIST_FIRST;
		} else if (answered == 1) {
			wanted = 0;
		}
		while (count < wanted || count == 0) {
			if (count == 0) {
				error = rf_sftp_room(place->sftp, call);
				if (error != 0)
					break;
			} else {
				room = sftp_client_room(client);
				if (room <= SFTP_ROOM_LEFT)
					break;
			}

			/* Sends one more READDIR. */
			error = sftp_list_queue(place, folder, &ring[(head + count) % SFTP_LIST_KEPT]);
			if (error != 0)
				break;

			/* It is under way. */
			count++;
		}

		/* Ends the list on a READDIR that could not be sent. */
		if (error != 0)
			break;

		/* The oldest one is next. */
		ask = ring[head];
		error = rf_sftp_ask_wait(&ask->ask, call);
		if (error != 0) {
			if (ask->message[0] != '\0')
				(void)snprintf(call->detail, sizeof(call->detail), "%s", ask->message);

			/* Ends the list on a READDIR that failed. */
			break;
		}

		/* The answered one leaves the ring. */
		head = (head + 1U) % SFTP_LIST_KEPT;
		count--;
		if (ask->ended != 0) {
			rf_sftp_ask_leave(&ask->ask);
			break;
		}

		/* Counts the answers that brought names. */
		answered++;

		/* The names go to the caller with no lock held; the ask is this thread's alone. */
		rf_link_unlock(link);

		/* Gives each name to the caller. */
		for (index = 0; index < ask->count; index++) {
			error = each(context, ask->names[index].name, &ask->names[index].info);
			if (error != 0)
				break;
		}

		/* Takes the lock again for the ring. */
		rf_link_lock(link);

		rf_sftp_ask_leave(&ask->ask);
		if (error != 0)
			break;
	}

	/* Leaves the READDIRs still under way; their answers are thrown away. */
	while (count != 0) {
		rf_sftp_ask_leave(&ring[head]->ask);
		head = (head + 1U) % SFTP_LIST_KEPT;
		count--;
	}

	/* Reports why the list is not whole. */
	if (error != 0)
		return error;

	/* Succeeded: the server told the last name. */
	return 0;
}

/* Queues one READDIR. */
static int
sftp_list_queue(
	struct rf_sftp_place *place,
	const struct rf_sftp_told *folder,
	struct sftp_list_ask **ask)
{
	struct rf_sftp_ask *base;
	int error;

	/* The session allocates the whole struct. */
	error = rf_sftp_ask_new(place->sftp, sizeof(**ask), sftp_list_reply, &base);
	if (error != 0)
		return error;

	/* The names it brings are freed with it. */
	base->release = sftp_list_release;

	/* Queues it on the folder's handle. */
	error = sftp_client_readdir(rf_sftp_client(place->sftp), folder->handle, folder->handle_size, &base->id);
	if (error != 0) {
		rf_sftp_ask_leave(base);
		return error;
	}

	/* Sends it off. */
	rf_sftp_ask_queued(base);

	/* Succeeded: it is under way. */
	*ask = (struct sftp_list_ask *)base;
	return 0;
}

/* Copies what a READDIR told, on the link's thread. */
static int
sftp_list_reply(
	struct rf_sftp_ask *base,
	const struct sftp_client_reply *reply)
{
	struct sftp_list_ask *ask;
	int error;

	/* Nobody reads what nobody waits for. */
	ask = (struct sftp_list_ask *)base;
	if (base->left != 0)
		return 0;

	/* An answer that could not be read fails this READDIR. */
	if (reply->error != 0)
		return EIO;

	/* The end of the folder is a status of its own. */
	if (reply->type == SSH_FXP_STATUS) {
		if (reply->code == SSH_FX_EOF) {
			ask->ended = 1;
			return 0;
		}

		/* Keeps the server's words with the refusal. */
		rf_sftp_message(reply, ask->message, sizeof(ask->message));
		error = rf_sftp_status(reply->code);
		if (error == 0)
			error = EIO;

		/* Reports why the folder could not be read on. */
		return error;
	}

	/* Only names may answer. */
	if (reply->type != SSH_FXP_NAME)
		return EIO;

	/* Copies the names. */
	error = sftp_list_copy(ask, reply);
	if (error != 0)
		return error;

	/* Succeeded: the names are kept. */
	return 0;
}

/* Copies the names of one reply, leaving out ".", ".." and what is not a name. */
static int
sftp_list_copy(
	struct sftp_list_ask *ask,
	const struct sftp_client_reply *reply)
{
	struct sftp_client *client;
	struct ssh_sftp_attrs attrs;
	const uint8_t *name;
	const uint8_t *long_name;
	const void *slash;
	size_t name_size;
	size_t long_size;
	struct sftp_name *entry;
	uint32_t index;
	int error;

	/* A reply without names has nothing to keep. */
	if (reply->count == 0)
		return 0;

	/* Makes a place for every name of the reply. */
	ask->names = calloc(reply->count, sizeof(*ask->names));
	if (ask->names == NULL)
		return ENOMEM;

	/* Each entry in turn. */
	client = rf_sftp_client(ask->ask.sftp);
	for (index = 0; index < reply->count; index++) {
		error = sftp_client_name_next(client, &name, &name_size, &long_name, &long_size, &attrs);
		if (error != 0)
			return EIO;

		/* An empty name is not a name. */
		if (name_size == 0)
			continue;

		/* The folder itself. */
		if (name_size == 1 && name[0] == '.')
			continue;

		/* Its parent. */
		if (name_size == 2 && name[0] == '.' && name[1] == '.')
			continue;

		/* A name with "/" would name something elsewhere. */
		slash = memchr(name, '/', name_size);
		if (slash != NULL)
			continue;

		/* The name's bytes as they are, with a NUL after them. */
		entry = &ask->names[ask->count];
		entry->name = malloc(name_size + 1U);
		if (entry->name == NULL)
			return ENOMEM;

		/* Fills the entry and counts it. */
		memcpy(entry->name, name, name_size);
		entry->name[name_size] = '\0';
		rf_sftp_info(&attrs, &entry->info);
		ask->count++;
	}

	/* Succeeded: the names are copied. */
	return 0;
}

/* Frees the names of a READDIR. */
static void
sftp_list_release(
	struct rf_sftp_ask *base)
{
	struct sftp_list_ask *ask;
	size_t index;

	/* Each name, then the array. */
	ask = (struct sftp_list_ask *)base;
	for (index = 0; index < ask->count; index++)
		free(ask->names[index].name);

	/* The array itself. */
	free(ask->names);
}

/*
 * Queues the READs of a range while the ring has a place.  A read with none
 * under way waits for room; one with some leaves places to other callers.
 */
static int
sftp_read_fill(
	struct sftp_reading *reading,
	struct rf_call *call)
{
	struct sftp_read_ask *ask;
	unsigned room;
	uint32_t size;
	int error;

	/* Asks for the next pieces. */
	while (reading->count < SFTP_READ_AHEAD && reading->next < reading->stop) {
		if (reading->count == 0) {
			error = rf_sftp_room(reading->place->sftp, call);
			if (error != 0)
				return error;
		} else {
			room = sftp_client_room(rf_sftp_client(reading->place->sftp));
			if (room <= SFTP_ROOM_LEFT)
				break;
		}

		/* A piece is the server's size, or what is left. */
		size = reading->place->read_size;
		if (reading->stop - reading->next < size)
			size = (uint32_t)(reading->stop - reading->next);

		/* Sends the READ for it. */
		error = sftp_read_queue(reading, reading->next, size, &ask);
		if (error != 0)
			return error;

		/* Puts it at the tail of the ring. */
		reading->ring[(reading->head + reading->count) % SFTP_READ_AHEAD] = ask;
		reading->count++;
		reading->next += size;
	}

	/* Succeeded: at least one is under way. */
	return 0;
}

/* Queues one READ with room for its bytes behind it. */
static int
sftp_read_queue(
	struct sftp_reading *reading,
	uint64_t offset,
	uint32_t length,
	struct sftp_read_ask **ask)
{
	struct rf_sftp_ask *base;
	struct sftp_read_ask *made;
	struct rf_sftp *sftp;
	int error;

	/* The bytes are part of the same allocation. */
	sftp = reading->place->sftp;
	error = rf_sftp_ask_new(sftp, sizeof(*made) + length, sftp_read_reply, &base);
	if (error != 0)
		return error;

	/* Keeps where the piece belongs. */
	made = (struct sftp_read_ask *)base;
	made->offset = offset;
	made->length = length;
	made->bytes = (uint8_t *)(made + 1);

	/* Queues it on the file's handle. */
	error = sftp_client_read(rf_sftp_client(sftp), reading->file->handle, reading->file->handle_size, offset, length, &base->id);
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

/* Copies what a READ told, on the link's thread. */
static int
sftp_read_reply(
	struct rf_sftp_ask *base,
	const struct sftp_client_reply *reply)
{
	struct sftp_read_ask *ask;
	int error;

	/* Nobody reads what nobody waits for. */
	ask = (struct sftp_read_ask *)base;
	if (base->left != 0)
		return 0;

	/* An answer that could not be read fails this READ. */
	if (reply->error != 0)
		return EIO;

	/* The end of the file is a status of its own. */
	if (reply->type == SSH_FXP_STATUS) {
		if (reply->code == SSH_FX_EOF) {
			ask->ended = 1;
			return 0;
		}

		/* Keeps the server's words with the refusal. */
		rf_sftp_message(reply, ask->message, sizeof(ask->message));
		error = rf_sftp_status(reply->code);
		if (error == 0)
			error = EIO;

		/* Reports why the piece could not be read. */
		return error;
	}

	/* Only bytes that fit what was asked may answer. */
	if (reply->type != SSH_FXP_DATA || reply->data_size > ask->length)
		return EIO;

	/* The bytes. */
	if (reply->data_size != 0)
		memcpy(ask->bytes, reply->data, reply->data_size);

	/* Keeps how many bytes came. */
	ask->got = (uint32_t)reply->data_size;
	return 0;
}

/*
 * Gives the end of the file when the server said it at position.  A range
 * that starts past the size the open told ends at that size, as the server
 * does not say where the file ends.
 */
static uint64_t
sftp_end_position(
	const struct sftp_reading *reading,
	uint64_t position)
{
	/* Past the end, the first READ only says that nothing is there. */
	if (position == reading->start && reading->start > reading->file->info.size)
		return reading->file->info.size;

	/* Everything before position was given. */
	return position;
}

/* Gives the bytes of a number of blocks, stopping at the largest number. */
static uint64_t
sftp_bytes(
	uint64_t blocks,
	uint64_t block_size)
{
	/* A count past the range is as large as it gets. */
	if (block_size != 0 && blocks > UINT64_MAX / block_size)
		return UINT64_MAX;

	/* Succeeded: the bytes. */
	return blocks * block_size;
}

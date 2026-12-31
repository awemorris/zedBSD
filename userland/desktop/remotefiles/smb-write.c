/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changes of the SMB backend (smb.h): writing, resizing and flushing an
 * open file, setting times, making folders, removing and renaming.  A removal
 * never goes through a link.  A write keeps up to 16 WRITEs
 * under way.  A range the server takes only in part has its rest sent before
 * anything after it counts.  After a refusal no more WRITE is sent, and every
 * one under way is waited for, so that none reaches the server after what the
 * caller does next.  A change that went and was not answered may still be
 * carried out, and the call says so.
 */

#include "userland/desktop/remotefiles/smb.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The most WRITEs one write keeps under way. */
#define SMB_WRITE_AHEAD		16U

/* One past the last offset, and size, a file can have. */
#define SMB_WRITE_LIMIT		((uint64_t)1 << 63)

/*
 * The statuses of a refused replacement that say nothing of why: the target
 * may be held open for a moment, and it may be a folder where a file is
 * moved, or a file where a folder is.
 */
#define SMB_WRITE_DENIED	0xc0000022U
#define SMB_WRITE_COLLISION	0xc0000035U

/* How long a replacement refused with STATUS_ACCESS_DENIED is asked again, and how often. */
#define SMB_RENAME_PATIENCE_MS	1000
#define SMB_RENAME_PAUSE_NS	50000000L

/* The first and the last second a server's time can say: the years 1601 to 9999. */
#define SMB_TIME_FIRST		(-11644473600LL)
#define SMB_TIME_LAST		253402300799LL

/* One WRITE under way; the client copies the bytes when it is queued. */
struct smb_write_ask {
	struct rf_smb_ask ask;
	uint64_t offset;
	uint32_t want;			/* of the range this one stands for */
	uint32_t asked;			/* by the request: less than want when credits are short */
	uint32_t written;		/* that the server took */
	uint32_t status;
	int garbled;			/* the answer could not be read, so what it did is not known */
};

/*
 * What one write carries: the ring of WRITEs under way, head first, and the
 * range and bytes of the caller.  Used by one thread with the connection's
 * lock held.
 */
struct smb_writing {
	struct rf_smb_server *server;
	struct rf_file *file;
	struct smb_write_ask *ring[SMB_WRITE_AHEAD];
	unsigned head;
	unsigned count;
	uint32_t piece;			/* the server's largest write */
	const uint8_t *bytes;		/* the caller's, of the range from start */
	uint64_t start;			/* of the range to write */
	uint64_t next;			/* the first byte not asked for yet */
	uint64_t stop;			/* one past the range */
};

static int smb_write_times(struct rf_smb_server *server, struct rf_call *call, unsigned which, const struct rf_info *info, struct smb_change *change);
static int smb_time_check(const struct timespec *time);
static int smb_write_remove(struct rf_smb_server *server, struct rf_call *call, const char *path, int folder);
static int smb_write_reached(struct rf_smb_server *server, struct rf_call *call, const char *path);
static int smb_write_is_link(const struct smb_info *info);
static int smb_write_replace_refused(struct rf_smb_server *server, struct rf_call *call, const char *from, const char *to, uint32_t status, int error);
static int64_t smb_write_now_ms(void);
static int smb_write_look(struct rf_smb_server *server, struct rf_call *call, const char *full, struct smb_info *info);
static int smb_write_fill(struct smb_writing *writing, struct rf_call *call);
static int smb_write_rest(struct smb_writing *writing, struct rf_call *call, uint64_t offset, uint32_t length);
static int smb_write_queue(struct smb_writing *writing, uint64_t offset, uint32_t length, struct smb_write_ask **ask);
static int smb_write_reply(struct rf_smb_ask *base, const struct smb_client_reply *reply);

/*
 * Writes all of a range, with several WRITEs under way.
 */
int
rf_smb_write(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	struct rf_smb_server *place;
	struct smb_writing writing;
	struct smb_client_facts facts;
	struct smb_write_ask *ask;
	uint64_t position;
	uint32_t missing;
	int answer;
	int refused;
	int unknown;
	int ended;
	int error;

	/* An empty range asks the server nothing, and a connection that ended gets nothing. */
	if (size == 0)
		return 0;
	place = server;
	error = rf_smb_dead(place);
	if (error != 0) {
		rf_smb_lost_words(call);
		return error;
	}

	/* A range past the last place a file has cannot be written. */
	if (offset > SMB_WRITE_LIMIT || (uint64_t)size > SMB_WRITE_LIMIT - offset)
		return EFBIG;

	/* Starts with an empty ring. */
	memset(&writing, 0, sizeof(writing));
	writing.server = place;
	writing.file = file;
	writing.bytes = bytes;
	writing.start = offset;
	writing.next = offset;
	writing.stop = offset + size;

	/* Sends ahead and takes the answers in the order they were asked. */
	rf_smb_lock(place->smb);

	smb_client_facts(rf_smb_client(place->smb), &facts);
	writing.piece = facts.write_max;
	if (writing.piece == 0)
		writing.piece = SMB_CLIENT_IO_MAX;
	refused = 0;
	error = 0;
	for (;;) {
		/* Ends once every byte was asked for and answered. */
		if (writing.count == 0 && writing.next >= writing.stop)
			break;

		/*
		 * While nothing was refused and the call goes on, the ring is filled
		 * again.  A rest that could not be asked for is kept for the next step:
		 * filling would lose why, and the range would be left with a hole.
		 */
		if (refused == 0 && error == 0) {
			error = rf_call_ended(call);
			if (error != 0)
				break;
			error = smb_write_fill(&writing, call);
		}

		/* A WRITE, or a rest, that could not be queued refuses the write too, unless nothing more can be waited for. */
		if (error != 0) {
			ended = rf_call_ended(call);
			if (error == ENOTCONN || ended != 0)
				break;
			refused = error;
			error = 0;
		}

		/* Nothing under way has nothing to wait for. */
		if (writing.count == 0)
			break;

		/* The oldest WRITE is the first that may fail. */
		ask = writing.ring[writing.head];
		answer = rf_smb_ask_wait(&ask->ask, call);
		if (ask->ask.wait.done == 0) {
			error = answer;
			break;
		}

		/* The answered WRITE leaves the ring. */
		writing.head = (writing.head + 1U) % SMB_WRITE_AHEAD;
		writing.count--;
		if (ask->garbled != 0)
			call->unsure = 1;

		/* Where it got to, and what of its range was not taken. */
		position = ask->offset + ask->written;
		missing = 0;
		if (ask->written < ask->want)
			missing = ask->want - ask->written;

		/* A success that took nothing would not end. */
		if (answer == 0 && ask->written == 0)
			answer = EIO;
		if (answer == 0) {
			/* The file is now at least this long, and the line is known to work. */
			if (file->info.size < position)
				file->info.size = position;
			rf_call_progress(call);
		} else if (refused == 0) {
			/* The first refusal in the order of the range is the one told. */
			refused = answer;
			(void)rf_smb_status(call, ask->status, answer);
		}

		rf_smb_ask_leave(&ask->ask);

		/* The rest of a range taken in part goes next. */
		if (refused == 0 && missing != 0)
			error = smb_write_rest(&writing, call, position, missing);
	}

	/* Leaves the WRITEs still under way; one not answered may have been done. */
	unknown = 0;
	while (writing.count != 0) {
		ask = writing.ring[writing.head];
		if (ask->ask.wait.done == 0)
			unknown = 1;

		/* Lets go of it; its answer is thrown away. */
		rf_smb_ask_leave(&ask->ask);
		writing.head = (writing.head + 1U) % SMB_WRITE_AHEAD;
		writing.count--;
	}

	rf_smb_unlock(place->smb);

	if (unknown != 0)
		call->unsure = 1;

	/* Reports the refusal, or why the answers did not all come. */
	if (refused != 0)
		return refused;
	if (error == ENOTCONN)
		rf_smb_lost_words(call);
	if (error != 0)
		return error;

	/* Succeeded: every byte is on the server. */
	return 0;
}

/*
 * Gives a file a new size.
 */
int
rf_smb_resize(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t size)
{
	struct rf_smb_server *place;
	struct rf_smb_request request;
	struct smb_client_reply reply;
	struct smb_change change;
	int error;

	/* A size a file cannot have is refused here. */
	if (size >= SMB_WRITE_LIMIT)
		return EFBIG;

	/* The size alone, never with times, so that a refused size leaves them as they were. */
	place = server;
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_SIZE;
	change.size = size;
	memset(&request, 0, sizeof(request));
	request.kind = RF_SMB_SET;
	request.handle = &file->handle;
	request.change = &change;
	request.changes = 1;
	error = rf_smb_request(place, call, &request, &reply, NULL);
	if (error == 0)
		error = rf_smb_status(call, reply.status, reply.error);
	if (error != 0)
		return error;

	/* The size the reads of this file count from. */
	rf_smb_lock(place->smb);

	file->info.size = size;

	rf_smb_unlock(place->smb);

	/* Succeeded: the server holds the new size. */
	return 0;
}

/*
 * Asks the server to put what was written to a file on its disk.  A server set
 * up not to wait for its disk answers success anyway.
 */
int
rf_smb_flush(
	void *server,
	struct rf_call *call,
	struct rf_file *file)
{
	struct rf_smb_server *place;
	struct rf_smb_request request;
	struct smb_client_reply reply;
	int error;

	/* A connection that ended holds nothing it can put on the disk. */
	place = server;
	error = rf_smb_dead(place);
	if (error != 0) {
		rf_smb_lost_words(call);
		return error;
	}

	/* A file only read has nothing to flush. */
	if (file->writing == 0)
		return 0;

	/* Waits for the server to have it. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SMB_FLUSH;
	request.handle = &file->handle;
	error = rf_smb_request(place, call, &request, &reply, NULL);
	if (error == 0)
		error = rf_smb_status(call, reply.status, reply.error);
	if (error != 0)
		return error;

	/* Succeeded: the server says it is on its disk. */
	return 0;
}

/*
 * Sets the times of a file or folder; a time not given stays.  The permission
 * bits are not kept.  A link would keep the time itself while what is shown is
 * what it leads to, so none of a link is set.
 */
int
rf_smb_set(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned which,
	const struct rf_info *info)
{
	struct rf_smb_server *place;
	struct rf_smb_request request;
	struct smb_client_reply reply;
	struct smb_change change;
	struct smb_info looked;
	char full[RF_SMB_PATH_ROOM];
	int linked;
	int error;

	/* What is to be set, if anything can be. */
	place = server;
	error = smb_write_times(place, call, which, info, &change);
	if (error != 0)
		return error;
	if (change.set == 0)
		return 0;

	/* The path under the share. */
	error = rf_smb_path(place, call, path, full, sizeof(full));
	if (error != 0)
		return error;

	/* A link or a junction is refused: the name itself would take the time. */
	error = smb_write_look(place, call, full, &looked);
	if (error != 0)
		return error;
	linked = smb_write_is_link(&looked);
	if (linked != 0) {
		(void)snprintf(call->detail, sizeof(call->detail), "%s", "link: its target keeps its times");
		return EOPNOTSUPP;
	}

	/* Sets them on the name. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SMB_SET_PATH;
	request.path = full;
	request.change = &change;
	request.changes = 1;
	error = rf_smb_request(place, call, &request, &reply, NULL);
	if (error == 0)
		error = rf_smb_status(call, reply.status, reply.error);
	if (error != 0)
		return error;

	/* Succeeded: the server holds the times. */
	return 0;
}

/*
 * Sets times of an open file, through its handle: of a link that was followed
 * the file itself takes them.  The caller writes nothing through it
 * afterwards, so that the server keeps the times set.
 */
int
rf_smb_set_file(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	unsigned which,
	const struct rf_info *info)
{
	struct rf_smb_server *place;
	struct rf_smb_request request;
	struct smb_client_reply reply;
	struct smb_change change;
	int error;

	/* What is to be set, if anything can be. */
	place = server;
	error = smb_write_times(place, call, which, info, &change);
	if (error != 0)
		return error;
	if (change.set == 0)
		return 0;

	/* Sets them on the handle, never with a size. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SMB_SET;
	request.handle = &file->handle;
	request.change = &change;
	request.changes = 1;
	error = rf_smb_request(place, call, &request, &reply, NULL);
	if (error == 0)
		error = rf_smb_status(call, reply.status, reply.error);
	if (error != 0)
		return error;

	/* Succeeded: the server holds the times. */
	return 0;
}

/*
 * Makes a folder.  The server keeps no mode, so the one asked is of no use.
 */
int
rf_smb_make_folder(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned mode)
{
	struct rf_smb_server *place;
	struct rf_smb_request request;
	struct smb_client_reply reply;
	struct smb_handle handle;
	char full[RF_SMB_PATH_ROOM];
	int error;

	/* A connection that ended gets nothing. */
	(void)mode;
	place = server;
	error = rf_smb_dead(place);
	if (error != 0) {
		rf_smb_lost_words(call);
		return error;
	}

	/* The folder's path under the share; the top is there. */
	error = rf_smb_path(place, call, path, full, sizeof(full));
	if (error != 0)
		return error;
	if (path[0] == '\0')
		return EEXIST;

	/* Makes it, which never takes a name that is there. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SMB_OPEN;
	request.path = full;
	request.open = SMB_OPEN_READ | SMB_OPEN_NEW | SMB_OPEN_FOLDER;
	request.changes = 1;
	error = rf_smb_request(place, call, &request, &reply, NULL);
	if (error == 0)
		error = rf_smb_status(call, reply.status, reply.error);
	if (error != 0)
		return error;
	if (reply.has_handle == 0)
		return 0;

	/* Waits for the handle to be let go, so that a rename or a removal that follows does not find it open. */
	handle = reply.handle;
	memset(&request, 0, sizeof(request));
	request.kind = RF_SMB_CLOSE;
	request.handle = &handle;
	error = rf_smb_request(place, call, &request, &reply, NULL);

	/* The folder is made whatever the close said; a close that was never queued goes later. */
	if (error != 0 && request.queued == 0) {
		rf_smb_lock(place->smb);

		rf_smb_drop(place->smb, &handle);

		rf_smb_unlock(place->smb);
	}

	/* Succeeded: the folder is there. */
	return 0;
}

/*
 * Removes a file or a link; a folder is EISDIR.  A link is removed itself,
 * and nothing is removed through a link on the way.  0 says that the server
 * took the mark to remove it: a name another client holds open stays until it
 * lets go, which a new list of the folder shows.
 */
int
rf_smb_remove_file(
	void *server,
	struct rf_call *call,
	const char *path)
{
	int error;

	/* The server refuses a folder. */
	error = smb_write_remove(server, call, path, 0);
	if (error != 0)
		return error;

	/* Succeeded: the server took the mark. */
	return 0;
}

/*
 * Removes an empty folder, as rf_smb_remove_file removes a file; a file or a
 * link is ENOTDIR and a folder with names in it ENOTEMPTY.
 */
int
rf_smb_remove_folder(
	void *server,
	struct rf_call *call,
	const char *path)
{
	int error;

	/* The server refuses what is not a folder. */
	error = smb_write_remove(server, call, path, 1);
	if (error != 0)
		return error;

	/* Succeeded: the server took the mark. */
	return 0;
}

/*
 * Renames within the share, a link itself.  Without RF_RENAME_REPLACE the
 * server refuses a name that is taken in one step.  A replacement the server
 * refuses because the target is open is asked again for a while; a refused
 * one changed nothing.  A rename that was not answered is never asked again.
 */
int
rf_smb_rename(
	void *server,
	struct rf_call *call,
	const char *from,
	const char *to,
	unsigned flags)
{
	struct rf_smb_server *place;
	struct rf_smb_request request;
	struct smb_client_reply reply;
	struct timespec pause;
	char full_from[RF_SMB_PATH_ROOM];
	char full_to[RF_SMB_PATH_ROOM];
	int64_t began;
	int64_t now;
	size_t length;
	int differ;
	int ended;
	int error;

	/* A connection that ended gets nothing. */
	place = server;
	error = rf_smb_dead(place);
	if (error != 0) {
		rf_smb_lost_words(call);
		return error;
	}

	/* The top stays, and a folder does not move into itself. */
	if (from[0] == '\0' || to[0] == '\0')
		return EINVAL;
	length = strlen(from);
	differ = strncmp(to, from, length);
	if (differ == 0 && to[length] == '/')
		return EINVAL;

	/* Both paths under the share. */
	error = rf_smb_path(place, call, from, full_from, sizeof(full_from));
	if (error != 0)
		return error;
	error = rf_smb_path(place, call, to, full_to, sizeof(full_to));
	if (error != 0)
		return error;

	/* What is asked. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SMB_RENAME;
	request.path = full_from;
	request.to = full_to;
	request.changes = 1;
	if ((flags & RF_RENAME_REPLACE) != 0)
		request.replace = 1;
	pause.tv_sec = 0;
	pause.tv_nsec = SMB_RENAME_PAUSE_NS;

	/* Asks, again while a replacement is refused outright and there is patience. */
	began = smb_write_now_ms();
	for (;;) {
		error = rf_smb_request(place, call, &request, &reply, NULL);
		if (error != 0)
			return error;
		error = rf_smb_status(call, reply.status, reply.error);
		if (error == 0)
			return 0;

		/* Only the refusal that a moment can change is asked again. */
		if (request.replace == 0 || reply.status != SMB_WRITE_DENIED || reply.error != 0)
			break;
		now = smb_write_now_ms();
		if (now - began >= SMB_RENAME_PATIENCE_MS)
			break;

		/* Waits without the lock, unless the call or the connection ended. */
		(void)nanosleep(&pause, NULL);
		ended = rf_call_ended(call);
		if (ended != 0)
			return ended;
		ended = rf_smb_dead(place);
		if (ended != 0) {
			rf_smb_lost_words(call);
			return ended;
		}

		call->detail[0] = '\0';
	}

	/* A refused replacement is told by what is at the two names. */
	if (request.replace != 0 && (reply.status == SMB_WRITE_DENIED || reply.status == SMB_WRITE_COLLISION))
		error = smb_write_replace_refused(place, call, full_from, full_to, reply.status, error);

	/* Reports why nothing was renamed. */
	return error;
}

/*
 * Turns what a caller would set into a change of times, the same for a name
 * and for a handle: nothing goes on a connection that ended or when a mode is
 * asked, and change->set is 0 when there is nothing to set.
 */
static int
smb_write_times(
	struct rf_smb_server *server,
	struct rf_call *call,
	unsigned which,
	const struct rf_info *info,
	struct smb_change *change)
{
	int error;

	/* A connection that ended gets nothing. */
	memset(change, 0, sizeof(*change));
	error = rf_smb_dead(server);
	if (error != 0) {
		rf_smb_lost_words(call);
		return error;
	}

	/* A mode is not kept, and then nothing is changed. */
	if ((which & RF_SET_MODE) != 0)
		return EOPNOTSUPP;

	/* The times must be ones the server can say. */
	if ((which & RF_SET_MODIFIED) != 0) {
		error = smb_time_check(&info->modified);
		if (error != 0)
			return error;
		change->set |= SMB_SET_MODIFIED;
		change->modified = info->modified;
	}

	if ((which & RF_SET_ACCESSED) != 0) {
		error = smb_time_check(&info->accessed);
		if (error != 0)
			return error;
		change->set |= SMB_SET_ACCESSED;
		change->accessed = info->accessed;
	}

	/* Succeeded: change says what to set. */
	return 0;
}

/* Refuses a time the server cannot say. */
static int
smb_time_check(
	const struct timespec *time)
{
	/* Outside the years it keeps, the engine would move it to the nearest one. */
	if ((int64_t)time->tv_sec < SMB_TIME_FIRST || (int64_t)time->tv_sec > SMB_TIME_LAST)
		return EINVAL;

	/* Succeeded: it can be said. */
	return 0;
}

/* Removes a name of a kind, once, after the folders on the way to it were looked at. */
static int
smb_write_remove(
	struct rf_smb_server *server,
	struct rf_call *call,
	const char *path,
	int folder)
{
	struct rf_smb_request request;
	struct smb_client_reply reply;
	char full[RF_SMB_PATH_ROOM];
	int error;

	/* A connection that ended gets nothing. */
	error = rf_smb_dead(server);
	if (error != 0) {
		rf_smb_lost_words(call);
		return error;
	}

	/* The top stays. */
	if (path[0] == '\0')
		return EINVAL;

	/* A removal through a link would take what the link leads to. */
	error = smb_write_reached(server, call, path);
	if (error != 0)
		return error;

	/* Asks once; a removal that was not answered may still be done. */
	error = rf_smb_path(server, call, path, full, sizeof(full));
	if (error != 0)
		return error;
	memset(&request, 0, sizeof(request));
	request.kind = RF_SMB_REMOVE;
	request.path = full;
	request.folder = folder;
	request.changes = 1;
	error = rf_smb_request(server, call, &request, &reply, NULL);
	if (error == 0)
		error = rf_smb_status(call, reply.status, reply.error);
	if (error != 0)
		return error;

	/* Succeeded: the server took the mark. */
	return 0;
}

/*
 * Refuses a path that goes through a link or a junction, looking at each folder
 * on the way from the top down.  The registration's own folder is above the
 * path and is not looked at.
 */
static int
smb_write_reached(
	struct rf_smb_server *server,
	struct rf_call *call,
	const char *path)
{
	struct smb_info looked;
	char parent[RF_SMB_PATH_ROOM];
	char full[RF_SMB_PATH_ROOM];
	size_t length;
	size_t at;
	int linked;
	int error;

	length = strlen(path);
	if (length >= sizeof(parent))
		return ENAMETOOLONG;
	memcpy(parent, path, length + 1U);

	/* Each "/" ends one folder on the way. */
	for (at = 1; at < length; at++) {
		if (parent[at] != '/')
			continue;
		parent[at] = '\0';
		error = rf_smb_path(server, call, parent, full, sizeof(full));
		if (error != 0)
			return error;
		error = smb_write_look(server, call, full, &looked);
		if (error != 0)
			return error;
		linked = smb_write_is_link(&looked);
		if (linked != 0) {
			(void)snprintf(call->detail, sizeof(call->detail), "%s", "link: the folder is reached through a link");
			return EACCES;
		}

		parent[at] = '/';
	}

	/* Succeeded: no folder on the way is a link. */
	return 0;
}

/* Tells whether a name is a symbolic link or a junction. */
static int
smb_write_is_link(
	const struct smb_info *info)
{
	/* Only a reparse point of one of those two kinds is. */
	if (info->kind != SMB_KIND_OTHER || (info->have & SMB_INFO_TAG) == 0)
		return 0;
	if (info->reparse_tag != RF_SMB_TAG_SYMLINK && info->reparse_tag != RF_SMB_TAG_JUNCTION)
		return 0;

	/* Succeeded: it is a link. */
	return 1;
}

/*
 * Gives the errno of a refused replacement: a folder where a file would go, a
 * file where a folder would go, or a target that stays busy or taken.  Looks
 * with a call of its own, so that the words stay the refusal's.  The refusal's
 * own errno stays when the names cannot be looked at.
 */
static int
smb_write_replace_refused(
	struct rf_smb_server *server,
	struct rf_call *call,
	const char *from,
	const char *to,
	uint32_t status,
	int error)
{
	struct rf_call probe;
	struct smb_info source;
	struct smb_info target;
	int looked;

	/* What is at the target, and then what was to move there. */
	probe = *call;
	probe.detail[0] = '\0';
	looked = smb_write_look(server, &probe, to, &target);
	if (looked != 0)
		return error;
	looked = smb_write_look(server, &probe, from, &source);
	if (looked != 0)
		return error;

	/* A file and a folder never replace one another. */
	if (target.kind == SMB_KIND_FOLDER && source.kind != SMB_KIND_FOLDER)
		return EISDIR;
	if (target.kind != SMB_KIND_FOLDER && source.kind == SMB_KIND_FOLDER)
		return ENOTDIR;

	/* The target is there and stays: it is held open, or it may not be taken. */
	if (status == SMB_WRITE_COLLISION)
		return EEXIST;
	return EBUSY;
}

/* Reads the monotonic clock in milliseconds. */
static int64_t
smb_write_now_ms(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: the time since a fixed point. */
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Looks at a name itself, once more when the server says it is not there. */
static int
smb_write_look(
	struct rf_smb_server *server,
	struct rf_call *call,
	const char *full,
	struct smb_info *info)
{
	struct rf_smb_request request;
	struct smb_client_reply reply;
	int tries;
	int error;

	/* A name being replaced can be missing for a moment. */
	memset(&request, 0, sizeof(request));
	request.kind = RF_SMB_LOOK;
	request.path = full;
	for (tries = 0; ; tries++) {
		error = rf_smb_request(server, call, &request, &reply, NULL);
		if (error == 0)
			error = rf_smb_status(call, reply.status, reply.error);
		if (error != ENOENT || tries != 0)
			break;
		call->detail[0] = '\0';
	}

	if (error != 0)
		return error;

	/* Succeeded: the facts of the name. */
	*info = reply.info;
	return 0;
}

/*
 * Queues the WRITEs of a range while the ring has a place.  A write with none
 * under way waits for room; one with some waits for its own answers.
 */
static int
smb_write_fill(
	struct smb_writing *writing,
	struct rf_call *call)
{
	struct smb_write_ask *ask;
	uint64_t left;
	uint32_t length;
	int error;

	/* Sends the next pieces. */
	while (writing->count < SMB_WRITE_AHEAD && writing->next < writing->stop) {
		/* A piece is the server's size, or what is left. */
		left = writing->stop - writing->next;
		length = writing->piece;
		if (left < length)
			length = (uint32_t)left;
		error = smb_write_queue(writing, writing->next, length, &ask);
		if (error == EAGAIN && writing->count != 0)
			break;
		if (error == EAGAIN) {
			error = rf_smb_again(writing->server->smb, call);
			if (error != 0)
				return error;
			continue;
		}

		/* Ends the filling on a WRITE that could not be sent. */
		if (error != 0)
			return error;

		/* A piece short of credits leaves the rest to the next one. */
		ask->want = ask->asked;
		writing->ring[(writing->head + writing->count) % SMB_WRITE_AHEAD] = ask;
		writing->count++;
		writing->next += ask->asked;
	}

	/* Succeeded: at least one is under way. */
	return 0;
}

/* Puts a WRITE of what an answer left out at the head of the ring, so that it is taken next. */
static int
smb_write_rest(
	struct smb_writing *writing,
	struct rf_call *call,
	uint64_t offset,
	uint32_t length)
{
	struct smb_write_ask *ask;
	int error;

	/* Waits while there is no room; the answers of the others make it. */
	for (;;) {
		error = smb_write_queue(writing, offset, length, &ask);
		if (error != EAGAIN)
			break;
		error = rf_smb_again(writing->server->smb, call);
		if (error != 0)
			break;
	}

	/* Ends the write when the rest could not be asked for. */
	if (error != 0)
		return error;

	/* The head's place was just freed. */
	writing->head = (writing->head + SMB_WRITE_AHEAD - 1U) % SMB_WRITE_AHEAD;
	writing->ring[writing->head] = ask;
	writing->count++;

	/* Succeeded: it is under way. */
	return 0;
}

/* Queues one WRITE of a range, standing for the whole of it; EAGAIN when the client has no room. */
static int
smb_write_queue(
	struct smb_writing *writing,
	uint64_t offset,
	uint32_t length,
	struct smb_write_ask **ask)
{
	struct rf_smb_ask *base;
	struct smb_write_ask *made;
	struct rf_smb *smb;
	const uint8_t *from;
	size_t size;
	int error;

	/* Makes the request. */
	smb = writing->server->smb;
	error = rf_smb_ask_new(smb, sizeof(*made), smb_write_reply, &base);
	if (error != 0)
		return error;
	made = (struct smb_write_ask *)base;
	made->offset = offset;
	made->want = length;

	/* Queues it on the file's handle; the client copies the bytes and may take fewer. */
	size = length;
	from = writing->bytes + (size_t)(offset - writing->start);
	error = smb_client_write(rf_smb_client(smb), &writing->file->handle, offset, from, &size, &base->id);
	if (error != 0) {
		rf_smb_ask_leave(base);
		error = rf_smb_queue_error(error);
		return error;
	}

	/* Sends it off. */
	made->asked = (uint32_t)size;
	rf_smb_ask_queued(base);

	/* Succeeded: it is under way. */
	*ask = made;
	return 0;
}

/* Keeps what a WRITE told, on the link's thread. */
static int
smb_write_reply(
	struct rf_smb_ask *base,
	const struct smb_client_reply *reply)
{
	struct smb_write_ask *ask;
	int refused;

	/* A refusal is kept for the caller's words. */
	ask = (struct smb_write_ask *)base;
	ask->status = reply->status;
	if (reply->status != 0) {
		refused = smb_status_errno(reply->status);
		if (refused == 0)
			refused = EIO;
		return refused;
	}

	/* An answer that could not be read, or says more than was asked, tells nothing. */
	if (reply->error != 0 || reply->size > ask->asked) {
		ask->garbled = 1;
		return EIO;
	}

	ask->written = (uint32_t)reply->size;

	/* Succeeded: the caller counts them. */
	return 0;
}

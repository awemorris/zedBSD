/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The server's file of a change (change-internal.h): its handle, and the
 * version that is the change's own.
 *
 * The server's file is written only while it is the version the change knows
 * (seen).  That version moves on only by the change's own writing: by what a
 * close of the handle that was written tells, or by a look at the name that
 * agrees with it.  A handle is kept from one round to the next only after such
 * a look (after a flush, or after the units a growing file got), and the name
 * is looked at again before the handle is used; a round that stops for any
 * reason closes it.  A size or a version that cannot be the change's own blocks
 * the change, and so does a handle lost before it told what it held.
 */

#include "userland/desktop/remotefiles/change-internal.h"

#include <errno.h>
#include <string.h>

/* The RF_CAN_* of the server. */
unsigned
rf_change_can(
	struct rf_changes *changes)
{
	struct rf_abilities abilities;
	int error;

	/* Nothing can be done before a first connection. */
	error = rf_server_abilities(changes->options.server, &abilities);
	if (error != 0)
		return 0;

	/* Succeeded: what the server can. */
	return abilities.can;
}

/*
 * Starts a call of the backend for a change, when a connection stands.  A
 * file opened on an earlier connection is gone: ENOTCONN.
 */
int
rf_change_enter(
	struct rf_changes *changes,
	struct rf_change *change,
	struct rf_turn *turn,
	int writing)
{
	int connected;
	int halting;
	int error;

	(void)pthread_mutex_lock(&changes->lock);

	halting = changes->halting;

	(void)pthread_mutex_unlock(&changes->lock);

	if (halting != 0)
		return CHANGE_YIELD;

	error = rf_server_ready(changes->options.server, &connected);
	if (error != 0)
		return error;
	if (connected == 0)
		return CHANGE_LATER;

	error = rf_server_enter(changes->options.server, turn, changes->options.patience_ms, changes->options.patience_ms, 1);
	if (error != 0)
		return error;
	if (change->file != NULL && turn->generation != change->generation) {
		change->file = NULL;
		change->written = 0;
		change->known = 0;
		rf_server_leave(changes->options.server, turn, ECANCELED);
		return ENOTCONN;
	}

	/* From here a halt, or a taker of the change for a write, gives the call up. */
	(void)pthread_mutex_lock(&changes->lock);

	change->turn = turn;
	change->writing = writing;
	if (changes->halting != 0 || (writing != 0 && change->wanted != 0))
		rf_server_give_up(changes->options.server, turn);

	(void)pthread_mutex_unlock(&changes->lock);

	/* Succeeded: rf_change_leave_call must follow. */
	return 0;
}

/* Ends a call of the backend for a change. */
void
rf_change_leave_call(
	struct rf_changes *changes,
	struct rf_change *change,
	struct rf_turn *turn,
	int error)
{
	(void)pthread_mutex_lock(&changes->lock);

	change->turn = NULL;
	change->writing = 0;
	if (error == 0)
		change->moved_ms = rf_change_now_ms();

	(void)pthread_mutex_unlock(&changes->lock);

	rf_server_leave(changes->options.server, turn, error);
}

/* Opens the server's file for writing, or looks at the one kept open, and compares its version. */
int
rf_change_open_file(
	struct rf_changes *changes,
	struct rf_change *change)
{
	const struct rf_backend *backend;
	struct rf_turn turn;
	struct rf_info info;
	struct rf_version version;
	struct rf_file *file;
	int same;
	int error;

	backend = rf_server_backend(changes->options.server);
	memset(&info, 0, sizeof(info));
	if (change->file == NULL) {
		error = rf_change_enter(changes, change, &turn, 0);
		if (error != 0)
			return error;
		file = NULL;
		error = backend->open_file(turn.object, &turn.call, change->edit->path, RF_OPEN_WRITE, 0, &info, &file);
		rf_change_leave_call(changes, change, &turn, error);
		if (error != 0)
			return error;
		change->file = file;
		change->generation = turn.generation;
		change->written = 0;

		/* What an earlier handle sent without telling may or may not be there: send it all. */
		if (change->edit->sending != 0 && change->known == 0)
			rf_change_forget(change);
		change->known = 0;
		change->server_size = info.size;
	} else {
		/* Another may have written since the handle was kept, or put another file at the name. */
		error = rf_change_look_name(changes, change, &info);
		if (error != 0)
			return error;
	}

	/* The server's file must be the one the change knows; nothing was written, so nothing is taken from it. */
	rf_version_of(&info, &version);
	same = rf_change_same(changes, change, &version);
	if (info.kind != RF_KIND_FILE || same == 0)
		return ESTALE;

	/* A time asked for earlier was taken after all. */
	if (change->timed != 0) {
		change->edit->seen = version;
		change->timed = 0;
		error = rf_change_save_record(changes, change);
		if (error != 0)
			return error;
	}

	/* Succeeded: the file is open, in a version the change knows. */
	return 0;
}

/* Cuts or lengthens the server's file to the size of the local one. */
int
rf_change_resize_file(
	struct rf_changes *changes,
	struct rf_change *change,
	uint64_t size)
{
	const struct rf_backend *backend;
	struct rf_turn turn;
	int error;

	error = rf_change_mark_sending(changes, change);
	if (error != 0)
		return error;

	backend = rf_server_backend(changes->options.server);
	error = rf_change_enter(changes, change, &turn, 0);
	if (error != 0)
		return error;
	change->written = 1;
	error = backend->resize(turn.object, &turn.call, change->file, size);
	rf_change_leave_call(changes, change, &turn, error);
	if (error != 0) {
		change->server_size = CHANGE_UNKNOWN;
		return error;
	}

	/* What was cut off the server no longer has. */
	rf_change_forget_beyond(change, size);
	change->server_size = size;

	/* Succeeded: the server's file has the size. */
	return 0;
}

/* Saves that the server may hold a part of the change, before the first call that changes its file. */
int
rf_change_mark_sending(
	struct rf_changes *changes,
	struct rf_change *change)
{
	int error;

	if (change->edit->sending != 0)
		return 0;
	change->edit->sending = 1;
	error = rf_change_save_record(changes, change);
	if (error != 0) {
		change->edit->sending = 0;
		return error;
	}

	/* Succeeded: the record says so. */
	return 0;
}

/* Looks at the server's file of a change by its name. */
int
rf_change_look_name(
	struct rf_changes *changes,
	struct rf_change *change,
	struct rf_info *info)
{
	const struct rf_backend *backend;
	struct rf_turn turn;
	int error;

	backend = rf_server_backend(changes->options.server);
	memset(info, 0, sizeof(*info));
	error = rf_change_enter(changes, change, &turn, 0);
	if (error != 0)
		return error;
	error = backend->look(turn.object, &turn.call, change->edit->path, 1, info);
	rf_change_leave_call(changes, change, &turn, error);
	if (error != 0)
		return error;

	/* Succeeded: info is what the name shows. */
	return 0;
}

/*
 * Tells whether a version of the server's file is the one the change knows:
 * seen, or, after a time was asked for, seen with that time.  Setting a time
 * changes the file's own change time, which is then not compared.
 */
int
rf_change_same(
	struct rf_changes *changes,
	const struct rf_change *change,
	const struct rf_version *now)
{
	struct rf_abilities abilities;
	struct rf_version expected;
	int64_t apart_ns;
	int64_t grain_ns;
	int64_t apart_s;
	int same;
	int error;

	same = rf_version_same(now, &change->edit->seen);
	if (same != 0)
		return 1;
	if (change->timed == 0 || (now->known & change->edit->seen.known & RF_INFO_MODIFIED) == 0)
		return 0;

	/* The server keeps the time asked for only as finely as it keeps any. */
	grain_ns = 1;
	error = rf_server_abilities(changes->options.server, &abilities);
	if (error == 0 && abilities.time_grain_ns > 1)
		grain_ns = (int64_t)abilities.time_grain_ns;
	apart_s = (int64_t)now->modified.tv_sec - (int64_t)change->timed_at.tv_sec;
	if (apart_s > 10 || apart_s < -10)
		return 0;
	apart_ns = apart_s * 1000000000 + (now->modified.tv_nsec - change->timed_at.tv_nsec);
	if (apart_ns >= grain_ns || apart_ns <= -grain_ns)
		return 0;

	/* Everything else must still be as it was. */
	expected = change->edit->seen;
	expected.known &= ~(unsigned)RF_INFO_CHANGED;
	expected.modified = now->modified;
	same = rf_version_same(now, &expected);
	return same;
}

/* What a look after a close must show: a file of the size written, in the version the change knows. */
int
rf_change_checked(
	struct rf_changes *changes,
	const struct rf_change *change,
	const struct rf_info *info,
	uint64_t size)
{
	struct rf_version version;
	int same;

	if (info->kind != RF_KIND_FILE || info->size != size)
		return EIO;
	rf_version_of(info, &version);
	same = rf_change_same(changes, change, &version);
	if (same == 0)
		return ESTALE;

	/* Succeeded: the name leads to what was written. */
	return 0;
}

/*
 * Takes the version a close told as the one the change knows, when something
 * was written through that handle: what it holds is then the change's own,
 * though maybe not all of it.  With nothing written a difference is somebody
 * else's and nothing is taken.
 */
void
rf_change_take_close(
	struct rf_changes *changes,
	struct rf_change *change,
	const struct rf_info *info)
{
	if (change->written == 0 || info->kind != RF_KIND_FILE)
		return;
	rf_version_of(info, &change->edit->seen);
	change->edit->sending = 1;
	change->written = 0;
	change->timed = 0;

	/* A record left with the older version only makes a later run careful. */
	(void)rf_change_save_record(changes, change);
}

/* Saves the record of a change the caller has. */
int
rf_change_save_record(
	struct rf_changes *changes,
	struct rf_change *change)
{
	int passing;
	int error;

	error = rf_edits_save(changes->options.edits, change->edit);
	if (error == ENOSPC || error == EDQUOT)
		return CHANGE_DISK_FULL;

	/* A failure that passes is waited out as the want of room is. */
	passing = rf_change_passes(error);
	if (passing != 0)
		return CHANGE_DISK_FULL;
	if (error != 0)
		return rf_change_modify_error(error);

	/* Succeeded: the record says what the change does. */
	return 0;
}

/*
 * Lets go of the server's file of a change, closing it when its connection
 * still stands and taking the version the close tells.  keep: nothing went
 * wrong with what was sent, and the hashes stay good when the close does.
 */
void
rf_change_drop_file(
	struct rf_changes *changes,
	struct rf_change *change,
	int keep)
{
	const struct rf_backend *backend;
	struct rf_turn turn;
	struct rf_info info;
	int64_t until_ms;
	int error;

	if (change->file == NULL)
		return;
	backend = rf_server_backend(changes->options.server);

	/* A connection that is only being checked is waited for, so that the handle is not lost on it. */
	until_ms = rf_change_now_ms() + CHANGE_TAKE_MS;
	for (;;) {
		error = rf_change_enter(changes, change, &turn, 0);
		if (error != CHANGE_LATER || rf_change_now_ms() >= until_ms ||
		    rf_server_phase(changes->options.server) != RF_PHASE_CONNECTED)
			break;
		(void)pthread_mutex_lock(&changes->lock);

		rf_change_wait(changes, rf_change_now_ms() + CHANGE_STANDING_MS);

		(void)pthread_mutex_unlock(&changes->lock);
	}
	if (error == 0) {
		memset(&info, 0, sizeof(info));
		error = backend->close_file(turn.object, &turn.call, change->file, &info);
		rf_change_leave_call(changes, change, &turn, error);
		rf_change_take_close(changes, change, &info);
	}

	/* A file that could not be closed goes with its connection. */
	change->file = NULL;
	change->written = 0;
	if (error == 0 && keep != 0)
		change->known = 1;
	else
		rf_change_forget(change);
}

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
 * (seen).  That version moves on only by what the change's own open handle
 * tells of the file, when asked or at the close, and only when what it tells
 * can be the change's own writing: with nothing written through the handle it
 * must still be seen; else the size must be one that the writes and the sets
 * of the size could have left, from size_low to size_high (the same when they
 * all went well).  A look at the name only checks that the name still leads to
 * that version; what it shows never becomes it.  Another's file, size or
 * version is left as it is, and blocks the change.
 *
 * A handle is kept from one round to the next only after such a check (after a
 * flush, or after the units a growing file got), and the name is looked at
 * again before the handle is used.  A round that stops for any reason leaves
 * the handle to be closed: nothing more is written through it, and it is
 * closed at once, or as soon as the server takes the close, for the version
 * it tells.  It is let go of unclosed only when its connection is gone, or
 * the changes are halted.  Such a lost handle, or a close that tells nothing,
 * leaves the record saying that the server may hold a part.  While the file
 * is still seen, all of it is read or sent again; a version that is not seen
 * is compared with what the change found and sent (change-reconcile.c), and
 * becomes seen only when all of it is one of them.  A write of a connection
 * that was cut may still arrive after that: the version check before the first
 * write then has the file compared again.  A truncating open that holds a
 * change back takes over its handle and copies the marks, so that the newer
 * one knows the server's file as the older one left it.
 *
 * A change that stops while nothing was written over what the server had (only
 * what the file grew by was sent) cuts the file back to that size, after the
 * same look, through its own handle.
 *
 * Before the first write or cut of a round what the server has is kept in the
 * marks on this disk (edit-hash.h), durably, then the handle must still show
 * the version the change knows, and only then does the record say that the
 * server may hold a part.  Marks that cannot be made or kept are taken away;
 * when that fails too, nothing is written yet.
 *
 * What the server is known to have holds on the connection it was learned on:
 * on another one, while something may not be flushed, it is read or sent
 * again, as the server may have lost it with its power.
 */

#include "userland/desktop/remotefiles/change-internal.h"

#include <errno.h>
#include <string.h>

static int change_own(struct rf_change *change, const struct rf_info *info);
static int change_still_seen(struct rf_changes *changes, struct rf_change *change);
static int change_keep_marks(struct rf_changes *changes, struct rf_change *change, uint64_t target);
static int change_write_marks(const char *directory, struct rf_change *change, uint64_t target);
static int change_close_entered(struct rf_changes *changes, struct rf_change *change, struct rf_turn *turn, int *taken);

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
 * How long a flush may take: the patience, and longer for the bytes written
 * since a flush last went well, which a slow server still has to put on its
 * disk.
 */
int64_t
rf_change_flush_ms(
	const struct rf_changes *changes,
	const struct rf_change *change)
{
	uint64_t more_ms;
	int64_t wait_ms;

	wait_ms = changes->options.patience_ms;
	more_ms = change->loose / CHANGE_FLUSH_RATE * 1000U + change->loose % CHANGE_FLUSH_RATE * 1000U / CHANGE_FLUSH_RATE;

	/* Never more than the longest, unless the patience itself is longer. */
	if (wait_ms >= CHANGE_FLUSH_MOST_MS)
		return wait_ms;
	if (more_ms >= (uint64_t)(CHANGE_FLUSH_MOST_MS - wait_ms))
		return CHANGE_FLUSH_MOST_MS;

	/* Succeeded: the wait. */
	return wait_ms + (int64_t)more_ms;
}

/*
 * Starts a call of the backend for a change, when a connection stands, that
 * ends after patience_ms without progress.  A file opened on an earlier
 * connection is gone: ENOTCONN.
 */
int
rf_change_enter(
	struct rf_changes *changes,
	struct rf_change *change,
	struct rf_turn *turn,
	int64_t patience_ms,
	int closing)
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

	error = rf_server_enter(changes->options.server, turn, patience_ms, patience_ms, 1);
	if (error != 0)
		return error;
	if (change->file != NULL && turn->generation != change->generation) {
		change->file = NULL;
		change->written = 0;
		change->known = 0;
		change->leaving = 0;
		change->trusted = 0;
		change->borrowed = 0;
		rf_server_leave(changes->options.server, turn, ECANCELED);
		return ENOTCONN;
	}

	/*
	 * From here a halt gives the call up, and so does a taker of the change,
	 * but not of a close: without what it tells, the change's own writing
	 * would look another's.
	 */
	(void)pthread_mutex_lock(&changes->lock);

	change->turn = turn;
	change->closing = closing;
	if (changes->halting != 0 || (closing == 0 && change->wanted != 0))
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
	change->closing = 0;
	if (error == 0)
		change->moved_ms = rf_change_now_ms();

	(void)pthread_mutex_unlock(&changes->lock);

	rf_server_leave(changes->options.server, turn, error);
}

/*
 * Opens the server's file for writing, or looks at the one kept open, and
 * compares its version.  A file opened in another version than seen while a
 * part of the change may be there is compared with that part.
 */
int
rf_change_open_file(
	struct change_sender *sender,
	struct rf_change *change)
{
	struct rf_changes *changes;
	const struct rf_backend *backend;
	struct rf_turn turn;
	struct rf_info info;
	struct rf_version version;
	struct rf_file *file;
	int readable;
	int connection;
	int known;
	int same;
	int error;

	changes = sender->changes;
	backend = rf_server_backend(changes->options.server);
	memset(&info, 0, sizeof(info));
	if (change->file == NULL) {
		error = rf_change_enter(changes, change, &turn, changes->options.patience_ms, 0);
		if (error != 0)
			return error;
		file = NULL;
		readable = 1;
		error = backend->open_file(turn.object, &turn.call, change->edit->path, RF_OPEN_READ | RF_OPEN_WRITE, 0, &info, &file);
		rf_change_leave_call(changes, change, &turn, error);

		/* A file the server does not let be read is only written; a server may refuse that with any errno. */
		connection = rf_change_of_connection(error);
		if (error != 0 && connection == 0 && error != ENOENT && error != EISDIR && error != ELOOP && error != ENAMETOOLONG) {
			error = rf_change_enter(changes, change, &turn, changes->options.patience_ms, 0);
			if (error != 0)
				return error;
			file = NULL;
			readable = 0;
			error = backend->open_file(turn.object, &turn.call, change->edit->path, RF_OPEN_WRITE, 0, &info, &file);
			rf_change_leave_call(changes, change, &turn, error);
		}
		if (error != 0)
			return error;
		change->file = file;
		change->readable = readable;

		/* Another connection: the server may have lost what was not flushed on the last one. */
		if (turn.generation != change->generation)
			change->known = 0;
		change->generation = turn.generation;
		change->written = 0;

		known = change->known;
		change->known = 0;
		change->size_low = info.size;
		change->size_high = info.size;

		/*
		 * What an earlier handle sent without telling may or may not be
		 * there: in the version seen, all of it is read or sent again; in
		 * another, the file is compared with it.
		 */
		if (change->edit->sending != 0 && known == 0) {
			rf_version_of(&info, &version);
			same = rf_version_same(&version, &change->edit->seen);
			if (same != 0) {
				rf_change_forget(change);
			} else if (info.kind == RF_KIND_FILE && readable != 0) {
				error = rf_change_reconcile(sender, change, &info);
				return error;
			}
		}
	} else {
		/* Another may have written since the handle was kept, or put another file at the name. */
		error = rf_change_look_name(changes, change, &info);
		if (error != 0)
			return error;
	}

	/* The server's file must be the one the change knows; nothing was written, so nothing is taken from it. */
	rf_version_of(&info, &version);
	same = rf_version_same(&version, &change->edit->seen);
	if (info.kind != RF_KIND_FILE || same == 0)
		return ESTALE;

	/* Succeeded: the file is open, in a version the change knows. */
	return 0;
}

/*
 * Before a write or a cut of the server's file.  The first of a round keeps
 * what the server has in the marks on this disk and then finds the open file
 * still in the version the change knows, so that only the saving of the record
 * is between that check and the write; then the record says that the server may
 * hold a part.  target is how long the round leaves the file.  A round that has
 * written goes on, its file checked and kept already.
 */
int
rf_change_begin_write(
	struct rf_changes *changes,
	struct rf_change *change,
	uint64_t target)
{
	int error;

	if (change->written == 0) {
		/*
		 * With a part sent, the file may be compared with the marks later:
		 * they must not take in what another wrote while the file was read.
		 */
		if (change->edit->sending != 0) {
			error = change_still_seen(changes, change);
			if (error != 0)
				return error;
		}
		error = change_keep_marks(changes, change, target);
		if (error != 0)
			return error;
		error = change_still_seen(changes, change);
		if (error != 0)
			return error;
	}
	error = rf_change_mark_sending(changes, change);
	if (error != 0)
		return error;

	/* Succeeded: the file may be written. */
	return 0;
}

/* Tells whether error stops the round whatever was asked: the connection's, or a yield. */
int
rf_change_of_connection(
	int error)
{
	/* The CHANGE_* are below zero. */
	if (error < 0)
		return 1;
	if (error == ENOTCONN || error == ENETUNREACH || error == ETIMEDOUT)
		return 1;
	if (error == ECANCELED || error == EBUSY)
		return 1;

	/* The server's answer about the file. */
	return 0;
}

/*
 * Cuts or lengthens the server's file to the size of the local one.  A cut in
 * the middle of a unit first reads the head the unit keeps, so that what it
 * holds after is told.
 */
int
rf_change_resize_file(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t size)
{
	struct rf_changes *changes;
	const struct rf_backend *backend;
	struct rf_unit_hash head;
	struct rf_turn turn;
	uint64_t unit;
	int in_unit;
	int known;
	int error;

	changes = sender->changes;
	unit = size / RF_UNIT;
	in_unit = size < change->size_low && size % RF_UNIT != 0;
	known = 0;
	memset(&head, 0, sizeof(head));
	head.length = RF_HASH_UNKNOWN;
	if (in_unit != 0) {
		error = rf_change_read_head(sender, change, size, &known);
		if (error != 0)
			return error;
		if (known != 0)
			rf_unit_hash_take(sender->buffer, (size_t)(size % RF_UNIT), &head);
	}

	error = rf_change_begin_write(changes, change, size);
	if (error != 0)
		return error;
	if (in_unit != 0) {
		error = rf_change_keep_after(change, unit, 1U, &head);
		if (error != 0)
			return error;
	}

	backend = rf_server_backend(changes->options.server);
	error = rf_change_enter(changes, change, &turn, changes->options.patience_ms, 0);
	if (error != 0)
		return error;
	change->written = 1;
	error = backend->resize(turn.object, &turn.call, change->file, size);
	rf_change_leave_call(changes, change, &turn, error);
	if (error != 0) {
		/* The file may have been cut or grown to it, or not. */
		if (change->size_low > size)
			change->size_low = size;
		if (change->size_high < size)
			change->size_high = size;
		return error;
	}

	/*
	 * What was cut off the server no longer has; the head of the unit it is in
	 * it still has, unless all is sent again.
	 */
	rf_change_forget_beyond(change, size);
	if (known != 0 && change->resend == 0 && unit < change->unit_count)
		change->units[unit] = head;
	change->size_low = size;
	change->size_high = size;

	/* Succeeded: the server's file has the size. */
	return 0;
}

/*
 * Saves that the server may hold a part of the change, before the first call
 * that changes its file.  From here the change has touched the server, and is
 * not thrown away as unused; one thrown away meanwhile sends nothing.
 */
int
rf_change_mark_sending(
	struct rf_changes *changes,
	struct rf_change *change)
{
	int unwanted;
	int error;

	/* Under the lock of the throwing away, so that the two cannot pass each other. */
	(void)pthread_mutex_lock(&changes->lock);

	unwanted = change->unwanted;
	if (unwanted == 0)
		change->touched = 1;

	(void)pthread_mutex_unlock(&changes->lock);

	if (unwanted != 0)
		return CHANGE_YIELD;

	if (change->edit->sending != 0)
		return 0;
	change->edit->sending = 1;
	error = rf_change_save_record(changes, change);
	if (error != 0) {
		change->edit->sending = 0;
		change->restore_size = CHANGE_UNKNOWN;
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
	error = rf_change_enter(changes, change, &turn, changes->options.patience_ms, 0);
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
 * Checks that the name shows the version the change knows, of size bytes; info
 * is what it shows.  Another size is EIO, tried again a few times; anything
 * else that differs is ESTALE.
 */
int
rf_change_check_name(
	struct rf_changes *changes,
	struct rf_change *change,
	uint64_t size,
	struct rf_info *info)
{
	struct rf_version version;
	int same;
	int error;

	error = rf_change_look_name(changes, change, info);
	if (error != 0)
		return error;
	if (info->kind != RF_KIND_FILE || info->size != size)
		return EIO;
	rf_version_of(info, &version);
	same = rf_version_same(&version, &change->edit->seen);
	if (same == 0)
		return ESTALE;

	/* Succeeded: the name leads to the change's own file. */
	return 0;
}

/*
 * Asks the open file what it is now and takes its version when it can be the
 * change's own.  The caller saves the record.
 */
int
rf_change_look_handle(
	struct rf_changes *changes,
	struct rf_change *change)
{
	const struct rf_backend *backend;
	struct rf_turn turn;
	struct rf_info info;
	int error;

	backend = rf_server_backend(changes->options.server);
	memset(&info, 0, sizeof(info));
	error = rf_change_enter(changes, change, &turn, changes->options.patience_ms, 0);
	if (error != 0)
		return error;
	error = backend->look_file(turn.object, &turn.call, change->file, &info);
	rf_change_leave_call(changes, change, &turn, error);
	if (error != 0)
		return error;

	/* Succeeded when the version is the change's own. */
	error = change_own(change, &info);
	return error;
}

/*
 * Closes the open file and takes the version the close tells, when it can be
 * the change's own.  When the file could not be reached it stays open.  The
 * caller saves the record when this succeeds.
 */
int
rf_change_close_file(
	struct rf_changes *changes,
	struct rf_change *change)
{
	struct rf_turn turn;
	int64_t patience_ms;
	int taken;
	int error;

	/* A server may answer the close only after what it has not flushed is on its disk. */
	patience_ms = changes->options.patience_ms;
	if (change->loose != 0)
		patience_ms = rf_change_flush_ms(changes, change);

	error = rf_change_enter(changes, change, &turn, patience_ms, 1);
	if (error != 0)
		return error;
	error = change_close_entered(changes, change, &turn, &taken);

	/* A version taken is kept before anything else can fail; an older record only makes a later run careful. */
	if (error != 0 && taken != 0)
		(void)rf_change_save_record(changes, change);
	return error;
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
 * Cuts off what the file grew by, for a change that stops, so that the server
 * has what it had before: only while nothing was written over that, through
 * the change's own open handle (not one left to be closed or taken over), and
 * after a look that finds the file the change's own.  The handle is closed and
 * the record says that nothing of the change is on the server.
 */
int
rf_change_restore(
	struct change_sender *sender,
	struct rf_change *change)
{
	struct rf_changes *changes;
	uint64_t size;
	int error;

	changes = sender->changes;

	if (change->restore_size == CHANGE_UNKNOWN || change->edit->sending == 0)
		return 0;
	if (change->file == NULL || change->leaving != 0 || change->borrowed != 0)
		return 0;

	/* Another's writing, in size or in version, is found here, and nothing is cut. */
	error = rf_change_look_handle(changes, change);
	if (error != 0)
		return error;

	/* Nothing is lengthened: a file shorter than it was is not the one grown. */
	size = change->restore_size;
	if (change->size_low < size)
		return ESTALE;
	error = rf_change_resize_file(sender, change, size);
	if (error != 0)
		return error;
	change->cursor = 0;
	error = rf_change_close_file(changes, change);
	if (error != 0)
		return error;

	/* The server has what it had: the record says that nothing is there. */
	change->edit->sending = 0;
	change->restore_size = CHANGE_UNKNOWN;
	error = rf_change_save_record(changes, change);
	if (error != 0)
		return error;

	/* Succeeded: the server's file is as it was. */
	return 0;
}

/*
 * Leaves the server's file of a change to be closed: nothing more is written
 * through it.  trusted: what the server said it took did arrive, and the
 * hashes are good once the close tells the change's own version.  It is
 * closed at once, unless a taker or a halt presses; else by a sender.
 */
void
rf_change_leave_file(
	struct rf_changes *changes,
	struct rf_change *change,
	int trusted)
{
	int pressed;

	if (change->file == NULL)
		return;

	/* One already left is closed when it can be, and what lost trust stays lost. */
	if (change->leaving != 0) {
		if (trusted == 0)
			change->trusted = 0;
		return;
	}
	change->leaving = 1;
	change->trusted = trusted;
	change->leave_due_ms = 0;

	(void)pthread_mutex_lock(&changes->lock);

	pressed = changes->halting != 0 || change->wanted != 0;

	(void)pthread_mutex_unlock(&changes->lock);

	/* One try, with no waiting; a connection being checked refuses it for now. */
	if (pressed == 0)
		(void)rf_change_close_left(changes, change);
}

/*
 * Closes a handle left to be closed and takes the version it tells, when it can
 * be the change's own.  0: nothing is left open; CHANGE_LATER: the call could
 * not be made, and is tried again in a while.
 */
int
rf_change_close_left(
	struct rf_changes *changes,
	struct rf_change *change)
{
	int error;

	if (change->file == NULL) {
		change->leaving = 0;
		return 0;
	}
	error = rf_change_close_file(changes, change);
	if (change->file != NULL) {
		change->leave_due_ms = rf_change_now_ms() + CHANGE_STANDING_MS;
		return CHANGE_LATER;
	}
	change->leaving = 0;

	/*
	 * The version is kept; after a close that told nothing of the change's
	 * own, all is sent again.  A comparing that gave way keeps what it found
	 * for the next one; known stays 0, so the next open compares or forgets.
	 */
	if (error == 0 && change->trusted != 0)
		change->known = 1;
	else if (change->checked == 0)
		rf_change_forget(change);
	if (error == 0)
		(void)rf_change_save_record(changes, change);
	return 0;
}

/*
 * Takes over the open file of an older change that this one holds back, with
 * what is known of it; it is closed before anything else is done with the
 * server's file.  The lock is held.
 */
void
rf_change_inherit(
	struct rf_change *change)
{
	struct rf_change *older;

	if (change->file != NULL)
		return;
	for (older = change->over; older != NULL; older = older->over) {
		if (older->file != NULL)
			break;
	}
	if (older == NULL)
		return;

	/*
	 * Only the version of the one held directly can be given back to it,
	 * should this one be thrown away; one further down is left to find
	 * the server's file not the one it knows.
	 */
	change->borrowed = older == change->over;
	if (change->borrowed != 0)
		change->older_seen = older->edit->seen;

	/* The hashes of the older one say nothing of the newer one's bytes. */
	change->file = older->file;
	change->generation = older->generation;
	change->written = older->written;
	change->loose = older->loose;
	change->size_low = older->size_low;
	change->size_high = older->size_high;
	change->leaving = 1;
	change->trusted = 0;
	change->leave_due_ms = 0;
	older->file = NULL;
	older->written = 0;
	older->leaving = 0;
	older->borrowed = 0;
}

/*
 * Looks at the open file before a round's first write.  With a part sent, the
 * version that is not seen may be the change's own, by a write of a cut
 * connection that arrived late: EIO, and the file is opened and compared
 * again.
 */
static int
change_still_seen(
	struct rf_changes *changes,
	struct rf_change *change)
{
	int error;

	error = rf_change_look_handle(changes, change);
	if (error == ESTALE && change->edit->sending != 0)
		return EIO;
	if (error != 0)
		return error;

	/* Succeeded: the file is in the version the change knows. */
	return 0;
}

/*
 * Keeps in the marks what the server has, before the first write of a round.
 * Marks that cannot be made or kept are taken away, so that no older content
 * stays beside a record that says something is there, and the sending goes on
 * without them; when they cannot be taken away, CHANGE_DISK_FULL: nothing is
 * written, and it is tried again.
 */
static int
change_keep_marks(
	struct rf_changes *changes,
	struct rf_change *change,
	uint64_t target)
{
	const char *directory;
	int error;

	/* The marks of this round, in place of what was there. */
	directory = rf_edits_directory(changes->options.edits);
	error = change_write_marks(directory, change, target);
	if (error == 0)
		return 0;

	/* Without them nothing of an older round may stay. */
	rf_marks_close(change->marks);
	change->marks = NULL;
	error = rf_marks_discard(directory, change->edit->number);
	if (error != 0)
		return CHANGE_DISK_FULL;

	/* Succeeded: there are no marks, and none that says anything old. */
	return 0;
}

/*
 * Writes the marks of a round and makes them durable: the record says that
 * nothing of the change is on the server, so older marks say nothing true any
 * more and are made again; else those of the change are used, or made when
 * there are none.  The known units are written when the marks are new or hashes
 * were read since.  Returns the errno that stopped it.
 */
static int
change_write_marks(
	const char *directory,
	struct rf_change *change,
	uint64_t target)
{
	uint64_t number;
	uint64_t size;
	uint64_t kept;
	int wrote;
	int error;

	number = change->edit->number;
	wrote = 0;
	if (change->edit->sending == 0) {
		rf_marks_close(change->marks);
		change->marks = NULL;
	} else if (change->marks == NULL) {
		error = rf_marks_open(directory, number, &change->marks);
		if (error != 0 && error != ENOENT && error != EINVAL)
			return error;
	}
	if (change->marks == NULL) {
		error = rf_marks_make(directory, number, change->size_low, &change->marks);
		if (error != 0)
			return error;
		change->fresh = 1;
		wrote = 1;
	}

	if (change->fresh != 0) {
		rf_change_keep_known(change);
		if (change->marks == NULL)
			return EIO;
		change->fresh = 0;
		wrote = 1;
	}

	/* The sizes of the header. */
	size = rf_marks_size(change->marks);
	kept = rf_marks_target(change->marks);
	error = 0;
	if (size != change->size_low || kept != target) {
		error = rf_marks_base(change->marks, change->size_low, target);
		wrote = 1;
	}
	if (error == 0 && wrote != 0)
		error = rf_marks_sync(change->marks);
	if (error != 0)
		return error;

	/* Succeeded: the marks say what the server has. */
	return 0;
}

/*
 * The one rule by which a version of the server's file becomes the change's:
 * info is what the change's open file told.  ESTALE: it cannot be the
 * change's own; EIO: the server told nothing.  A handle once found ESTALE is
 * believed no further: from then only the version the change already knows is
 * taken from it, so another's file that comes back to a size the change could
 * have left is not taken at its close.
 */
static int
change_own(
	struct rf_change *change,
	const struct rf_info *info)
{
	struct rf_version version;
	int same;

	if (info->kind == RF_KIND_NONE)
		return EIO;
	if (info->kind != RF_KIND_FILE) {
		change->written = 0;
		return ESTALE;
	}
	rf_version_of(info, &version);

	/* With nothing written through it, any difference is another's. */
	if (change->written == 0) {
		same = rf_version_same(&version, &change->edit->seen);
		if (same == 0)
			return ESTALE;
	} else {
		/* A size that the change's own writing cannot have left is another's. */
		if (info->size < change->size_low || info->size > change->size_high) {
			change->written = 0;
			return ESTALE;
		}
		change->edit->seen = version;
	}
	change->size_low = info->size;
	change->size_high = info->size;
	change->written = 0;

	/* Succeeded: the version is the change's own. */
	return 0;
}

/*
 * Closes the open file of a change whose call was entered; *taken says that
 * the version it told was taken as new.  A close that fails may still tell.
 */
static int
change_close_entered(
	struct rf_changes *changes,
	struct rf_change *change,
	struct rf_turn *turn,
	int *taken)
{
	const struct rf_backend *backend;
	struct rf_info info;
	int written;
	int owned;
	int error;

	backend = rf_server_backend(changes->options.server);
	memset(&info, 0, sizeof(info));
	error = backend->close_file(turn->object, &turn->call, change->file, &info);
	change->file = NULL;
	rf_change_leave_call(changes, change, turn, error);

	/* A server may report at the close what it could not keep. */
	if (error != 0)
		change->resend = 1;

	written = change->written;
	owned = change_own(change, &info);
	change->written = 0;
	*taken = owned == 0 && written != 0;

	/* What the close of a file taken over tells of the older one's writing is its own too. */
	if (change->borrowed != 0 && *taken != 0) {
		change->owed = 1;
		change->owed_seen = change->edit->seen;
	}
	change->borrowed = 0;
	if (error != 0)
		return error;

	/* Succeeded when the version is the change's own. */
	return owned;
}

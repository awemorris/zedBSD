/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The senders of the changes (change-internal.h): which change is taken next,
 * one round of its sending, and what a failure leaves.
 *
 * The server's file is written only while it is the version the change knows
 * (seen).  That version moves on only by the change's own writing: by what a
 * close of the handle that was written tells, or by a look at the name that
 * agrees with it.  A handle is kept from one round to the next only after such
 * a look (after a flush, or after the units a growing file got), and the name
 * is looked at again before the handle is used; a round that stops for any
 * reason closes it.  A size or a version that cannot be the change's own blocks
 * the change, and so does a handle lost before it told what it held.
 *
 * A file that stays open and grows is sent every grow_ms, only the whole units
 * past what the server has; it is never blocked by that.
 *
 * A change whose bytes the disk here may have lost is never sent again.  The
 * bytes are flushed before they are sent, the units of a growing file too.
 */

#include "userland/desktop/remotefiles/change-internal.h"

#include <sys/stat.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static unsigned change_can(struct rf_changes *changes);
static void change_back_off(struct rf_change *change, int64_t first_ms, int64_t most_ms);
static int change_wants_send(const struct rf_change *change);
static void change_drop_over(struct rf_change *change);
static struct rf_change *change_pick(struct rf_changes *changes, int connected, int64_t now_ms, int64_t *wake_ms, int *put_away, int *grow);
static int change_grows(const struct rf_changes *changes, const struct rf_change *change, int connected);
static int change_run(struct change_sender *sender, struct rf_change *change, int put_away, int grow, int connected);
static void change_grow(struct change_sender *sender, struct rf_change *change);
static int change_flush(struct rf_changes *changes, struct rf_change *change, struct change_waiter **answers);
static int change_grown(struct rf_changes *changes, struct rf_change *change);
static int change_send(struct change_sender *sender, struct rf_change *change);
static int change_open(struct rf_changes *changes, struct rf_change *change);
static int change_resize(struct rf_changes *changes, struct rf_change *change, uint64_t size);
static int change_finish(struct rf_changes *changes, struct rf_change *change, uint64_t size, uint64_t epoch, struct rf_info *info, int *closed);
static int change_look(struct rf_changes *changes, struct rf_change *change, struct rf_info *info);
static int change_same(struct rf_changes *changes, const struct rf_change *change, const struct rf_version *now);
static int change_checked(struct rf_changes *changes, const struct rf_change *change, const struct rf_info *info, uint64_t size);
static void change_take_close(struct rf_changes *changes, struct rf_change *change, const struct rf_info *info);
static int change_save(struct rf_changes *changes, struct rf_change *change);
static int change_done(struct change_sender *sender, struct rf_change *change, uint64_t epoch, const struct rf_info *info, int closed);
static int change_failed(struct change_sender *sender, struct rf_change *change, uint64_t epoch, int error);
static void change_drop_file(struct rf_changes *changes, struct rf_change *change, int keep);

/* The RF_CAN_* of the server. */
static unsigned
change_can(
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

/* Sets when a change that failed is tried again: the wait doubles, up to its longest.  The lock is held. */
static void
change_back_off(
	struct rf_change *change,
	int64_t first_ms,
	int64_t most_ms)
{
	change->interval_ms *= 2;
	if (change->interval_ms < first_ms)
		change->interval_ms = first_ms;
	if (change->interval_ms > most_ms)
		change->interval_ms = most_ms;
	change->due_ms = rf_change_now_ms() + change->interval_ms;
}

/* Tells whether a change has something the server is to get now; the lock is held. */
static int
change_wants_send(
	const struct rf_change *change)
{
	if (change->held_by != NULL || change->unwanted != 0 || change->sent != 0 || change->blocked != 0)
		return 0;

	/* Nothing of a disk that may have lost bytes goes to the server. */
	if (change->doubtful != 0)
		return 0;

	/* An fsync's bytes, or a release's. */
	return change->waiters != NULL || (change->modifiers == 0 && change->epoch != 0);
}

/* Throws away every older change that a change, now durable, holds.  The lock is held. */
static void
change_drop_over(
	struct rf_change *change)
{
	struct rf_change *older;
	struct rf_change *next;

	/* The newer file replaced them all; their fsyncs wait for it. */
	for (older = change->over; older != NULL; older = next) {
		next = older->over;
		older->unwanted = 1;
		older->held_by = NULL;
		older->over = NULL;
		older->due_ms = rf_change_now_ms();
		rf_change_move_waiters(older, change);
	}
	change->over = NULL;
}

/* Takes one change after another and does what it needs, until the halt. */
void *
rf_change_sender_main(
	void *argument)
{
	struct change_sender *sender;
	struct rf_changes *changes;
	struct rf_change *change;
	struct change_waiter *answers;
	int64_t now_ms;
	int64_t wake_ms;
	int64_t poll_ms;
	int connected;
	int put_away;
	int grow;
	int freed;

	sender = argument;
	changes = sender->changes;
	poll_ms = CHANGE_POLL_MS;
	if (changes->options.retry_ms < poll_ms)
		poll_ms = changes->options.retry_ms;

	for (;;) {
		/* The connection is asked outside the lock, the last one taken. */
		connected = rf_server_phase(changes->options.server) == RF_PHASE_CONNECTED;

		(void)pthread_mutex_lock(&changes->lock);

		if (changes->halting != 0) {
			(void)pthread_mutex_unlock(&changes->lock);
			break;
		}

		/* Nothing to do: sleeps until a change does or a time comes. */
		now_ms = rf_change_now_ms();
		wake_ms = now_ms + poll_ms;
		change = change_pick(changes, connected, now_ms, &wake_ms, &put_away, &grow);
		if (change == NULL) {
			changes->idle++;
			if (changes->list == NULL)
				(void)pthread_cond_wait(&changes->wake, &changes->lock);
			else
				rf_change_wait(changes, wake_ms);
			changes->idle--;
			(void)pthread_mutex_unlock(&changes->lock);
			continue;
		}
		change->busy = 1;
		if (put_away != 0)
			change->ending = 1;

		(void)pthread_mutex_unlock(&changes->lock);

		freed = change_run(sender, change, put_away, grow, connected);
		if (freed == 0) {
			(void)pthread_mutex_lock(&changes->lock);

			rf_change_give_back(changes, change);

			(void)pthread_mutex_unlock(&changes->lock);
		}

		/* The fsyncs are told once the change is free to be used again. */
		answers = sender->answers;
		sender->answers = NULL;
		rf_change_deliver(answers);
	}

	return NULL;
}

/*
 * Chooses the change a sender takes next, an fsync's first and then the one
 * that waited longest, and last a growing file (*grow); NULL when there is
 * none, with *wake_ms made earlier when one becomes due.  The lock is held.
 */
static struct rf_change *
change_pick(
	struct rf_changes *changes,
	int connected,
	int64_t now_ms,
	int64_t *wake_ms,
	int *put_away,
	int *grow)
{
	struct rf_change *change;
	struct rf_change *grower;
	struct rf_change *best;
	struct change_waiter *waiter;
	int best_put_away;
	int best_waiting;
	int waiting;
	int disk;
	int net;
	int growing;
	int end;

	best = NULL;
	grower = NULL;
	best_put_away = 0;
	best_waiting = 0;
	for (change = changes->list; change != NULL; change = change->next) {
		if (change->busy != 0 || change->wanted != 0)
			continue;
		if (connected != 0 && change->offline != 0) {
			change->offline = 0;
			change->due_ms = now_ms;
		}

		/* A file that stays open is sent as it grows, after everything else. */
		growing = change_grows(changes, change, connected);
		if (growing != 0 && change->grow_due_ms > now_ms) {
			if (change->grow_due_ms < *wake_ms)
				*wake_ms = change->grow_due_ms;
		} else if (growing != 0 && (grower == NULL || change->grow_due_ms < grower->grow_due_ms)) {
			grower = change;
		}

		/* What nobody uses and the server has, or nobody wants, is put away. */
		end = (change->unwanted != 0 || change->sent != 0) && change->users == 0;

		/* One whose record found no room waits its time whole. */
		if (end == 0 && change->disk_due_ms > now_ms) {
			if (change->disk_due_ms < *wake_ms)
				*wake_ms = change->disk_due_ms;
			continue;
		}
		disk = 0;
		net = 0;
		waiting = 0;
		if (end == 0) {
			if (change->unwanted != 0 || change->sent != 0 || change->unflushed != 0 || change->doubtful != 0)
				continue;

			/* The disk's part needs no connection and waits for no time. */
			disk = change->modifiers == 0 && change->epoch != change->closed_epoch;
			for (waiter = change->waiters; waiter != NULL; waiter = waiter->next) {
				waiting = 1;
				if (waiter->durable == 0)
					disk = 1;
			}
			net = change_wants_send(change);
			if (disk == 0 && net == 0)
				continue;
			if (disk == 0 && connected == 0) {
				change->offline = 1;
				continue;
			}
		}
		if (disk == 0 && change->due_ms > now_ms) {
			if (change->due_ms < *wake_ms)
				*wake_ms = change->due_ms;
			continue;
		}

		/* An fsync goes first, then what has waited longest. */
		if (best != NULL && best_waiting > waiting)
			continue;
		if (best != NULL && best_waiting == waiting && best->since_ms <= change->since_ms)
			continue;
		best = change;
		best_waiting = waiting;
		best_put_away = end;
	}
	*put_away = best_put_away;
	*grow = 0;
	if (best == NULL && grower != NULL) {
		best = grower;
		*grow = 1;
	}

	/* Succeeded: the change, or NULL. */
	return best;
}

/* Tells whether a change is of a file still being written that may be sent as it grows; the lock is held. */
static int
change_grows(
	const struct rf_changes *changes,
	const struct rf_change *change,
	int connected)
{
	if (changes->options.grow_ms <= 0 || connected == 0 || change->grow_off != 0)
		return 0;
	if (change->modifiers == 0 || change->waiters != NULL)
		return 0;

	/* Nothing of a disk that may have lost bytes goes to the server. */
	if (change->doubtful != 0)
		return 0;

	/* Not one that is blocked, held or done with. */
	return change->blocked == 0 && change->unflushed == 0 && change->unwanted == 0 && change->sent == 0 && change->held_by == NULL;
}

/* Tells whether an fsync waits on a change no sender can take, so that this one gives way.  The lock is held. */
int
rf_change_more_urgent(
	struct rf_changes *changes,
	struct rf_change *change)
{
	struct rf_change *other;
	int64_t now_ms;
	int wants;

	if (change->waiters != NULL || changes->idle != 0)
		return 0;

	now_ms = rf_change_now_ms();
	for (other = changes->list; other != NULL; other = other->next) {
		if (other == change || other->waiters == NULL || other->due_ms > now_ms)
			continue;
		wants = change_wants_send(other);
		if (other->busy == 0 && other->wanted == 0 && wants != 0)
			return 1;
	}

	/* Nothing more urgent waits. */
	return 0;
}

/*
 * Does what a change needs: the disk's part, and, with a connection, a round
 * of sending.  Returns 1 when the change was freed.
 */
static int
change_run(
	struct change_sender *sender,
	struct rf_change *change,
	int put_away,
	int grow,
	int connected)
{
	struct rf_changes *changes;
	int go;
	int error;
	int freed;

	changes = sender->changes;
	if (put_away != 0) {
		freed = rf_change_put_away(changes, change, &sender->answers);
		return freed;
	}
	if (grow != 0) {
		change_grow(sender, change);
		return 0;
	}

	error = rf_change_disk(changes, change, &sender->answers);
	if (error != 0)
		return 0;

	/* The sending waits for a connection, its time and nobody that wants the change. */
	(void)pthread_mutex_lock(&changes->lock);

	go = change_wants_send(change);
	if (go != 0 && connected == 0) {
		change->offline = 1;
		go = 0;
	}
	if (changes->halting != 0 || change->wanted != 0 || change->due_ms > rf_change_now_ms())
		go = 0;

	(void)pthread_mutex_unlock(&changes->lock);

	if (go == 0)
		return 0;

	freed = change_send(sender, change);
	return freed;
}

/*
 * Sends the whole units that a file still being written has grown past what
 * the server has, without a flush, a close or a time.  A server's file that is
 * not the one known is left for the release to find.  The caller has the
 * change.
 */
static void
change_grow(
	struct change_sender *sender,
	struct rf_change *change)
{
	struct rf_changes *changes;
	struct stat status;
	uint64_t size;
	uint64_t first;
	int looked;
	int keep;
	int taken;
	int error;

	changes = sender->changes;
	(void)pthread_mutex_lock(&changes->lock);

	change->grow_due_ms = rf_change_now_ms() + changes->options.grow_ms;

	(void)pthread_mutex_unlock(&changes->lock);

	looked = fstat(change->descriptor, &status);
	if (looked != 0)
		return;
	size = (uint64_t)status.st_size;

	/* Nothing past what the server has is asked about nothing. */
	if (change->server_size != CHANGE_UNKNOWN && size / RF_UNIT <= (change->server_size + RF_UNIT - 1U) / RF_UNIT)
		return;

	/* Only bytes on the disk are sent: what was not written back may be lost before it is read. */
	error = change_flush(changes, change, &sender->answers);
	if (error != 0)
		return;

	rf_change_fit(change, size);
	error = change_open(changes, change);
	if (error == 0) {
		first = (change->server_size + RF_UNIT - 1U) / RF_UNIT;
		error = rf_change_send_grown(sender, change, first, size / RF_UNIT);
	}

	/* What was written must be told by the name before the handle is kept. */
	if (change->written != 0) {
		taken = change_grown(changes, change);
		if (taken != 0)
			error = taken;
	}
	if (error == 0 || (error == CHANGE_YIELD && change->written == 0))
		return;

	/* Somebody else's file: nothing more until the next write; the release finds it. */
	if (error == ESTALE) {
		(void)pthread_mutex_lock(&changes->lock);

		change->grow_off = 1;

		(void)pthread_mutex_unlock(&changes->lock);
	}
	keep = error == CHANGE_YIELD || error == CHANGE_LATER;
	change_drop_file(changes, change, keep);
}

/*
 * Flushes the bytes of a change the caller has.  A failure that may have lost
 * bytes makes the change doubtful for good and answers its fsyncs with EIO; one
 * that passes changes nothing.  Returns the errno.
 */
static int
change_flush(
	struct rf_changes *changes,
	struct rf_change *change,
	struct change_waiter **answers)
{
	int passing;
	int error;

	error = rf_edits_sync(change->descriptor);
	if (error == 0)
		return 0;

	/* Nothing was lost by one that passes: the caller tries again later. */
	passing = rf_change_passes(error);
	if (passing != 0)
		return error;

	/* Bytes may be lost: the record stays OPEN, and nothing is sent again. */
	(void)pthread_mutex_lock(&changes->lock);

	change->doubtful = 1;
	change->blocked = EIO;
	rf_change_answer_all(change, EIO, answers);

	(void)pthread_mutex_unlock(&changes->lock);

	return EIO;
}

/* Takes the version the name shows after a growing file got its units; returns 0 or why not. */
static int
change_grown(
	struct rf_changes *changes,
	struct rf_change *change)
{
	struct rf_info info;
	struct rf_version version;
	int other;
	int error;

	error = change_look(changes, change, &info);
	if (error != 0)
		return error;
	if (info.kind != RF_KIND_FILE)
		return EIO;

	/*
	 * Only the size the writes made is the change's own: another writer's
	 * file is left, and its version is not taken for the change's, neither
	 * here nor by the close.
	 */
	if (change->server_size != CHANGE_UNKNOWN && info.size != change->server_size) {
		change->written = 0;
		return ESTALE;
	}

	/* A name that leads to another file is another's. */
	rf_version_of(&info, &version);
	other = (version.known & change->edit->seen.known & RF_INFO_ID) != 0 && version.id != change->edit->seen.id;
	if (other != 0)
		return ESTALE;

	change->edit->seen = version;
	change->written = 0;
	change->timed = 0;
	error = change_save(changes, change);
	if (error != 0)
		return error;

	/* Succeeded: the version is the change's own. */
	return 0;
}

/*
 * The disk's part of a change the caller has: the bytes are flushed for the
 * fsyncs, and, once released, the record says CLOSED, only after the flush
 * went well.  A CLOSED change discards what it holds.  A flush that fails in a
 * way that may lose bytes makes the change doubtful for good.  Returns the
 * errno that stopped it.
 */
int
rf_change_disk(
	struct rf_changes *changes,
	struct rf_change *change,
	struct change_waiter **answers)
{
	struct change_waiter *waiter;
	struct timespec modified;
	struct timespec changed;
	uint64_t epoch;
	int closing;
	int flushing;
	int unflushed;
	int passing;
	int error;

	/* What there is to do, and the fsyncs that are waiting for it. */
	(void)pthread_mutex_lock(&changes->lock);

	/* Nothing of a disk that may have lost bytes is flushed, saved or called whole again. */
	if (change->doubtful != 0) {
		change->blocked = EIO;
		rf_change_answer_all(change, EIO, answers);
		(void)pthread_mutex_unlock(&changes->lock);

		return EIO;
	}

	/* A release that the record already calls whole is on the disk, whatever a flush would say now. */
	if (change->modifiers == 0 && change->closed_epoch == change->epoch) {
		for (waiter = change->waiters; waiter != NULL; waiter = waiter->next)
			waiter->durable = 1;
	}

	closing = change->modifiers == 0 && change->epoch != change->closed_epoch && change->unwanted == 0 && change->sent == 0;
	flushing = closing;
	unflushed = change->unflushed;
	for (waiter = change->waiters; waiter != NULL; waiter = waiter->next) {
		waiter->sync_marked = 1;
		if (waiter->durable == 0)
			flushing = 1;
	}
	epoch = change->epoch;
	modified = change->modified;
	changed = change->changed;

	(void)pthread_mutex_unlock(&changes->lock);

	if (flushing == 0 || unflushed != 0)
		return 0;

	error = change_flush(changes, change, answers);
	passing = rf_change_passes(error);
	if (passing != 0) {
		/* Nothing was lost: it is tried again in a while, and the fsyncs wait their time. */
		(void)pthread_mutex_lock(&changes->lock);

		change_back_off(change, changes->options.retry_ms, changes->options.retry_ms * CHANGE_BACKOFF_MOST);
		change->disk_due_ms = change->due_ms;

		(void)pthread_mutex_unlock(&changes->lock);
	}
	if (error != 0)
		return error;

	/* The bytes of the fsyncs that were there are on the disk now. */
	(void)pthread_mutex_lock(&changes->lock);

	for (waiter = change->waiters; waiter != NULL; waiter = waiter->next) {
		if (waiter->sync_marked != 0)
			waiter->durable = 1;
	}

	(void)pthread_mutex_unlock(&changes->lock);

	if (closing == 0)
		return 0;

	/* Now the record says that the bytes are whole. */
	change->edit->modified = modified;
	change->edit->changed = changed;
	change->edit->phase = RF_EDIT_CLOSED;
	error = rf_edits_save(changes->options.edits, change->edit);
	if (error != 0) {
		change->edit->phase = RF_EDIT_OPEN;
		passing = rf_change_passes(error);
		if (error == ENOSPC || error == EDQUOT)
			passing = 1;
		error = rf_change_modify_error(error);
		(void)pthread_mutex_lock(&changes->lock);

		/* The record on the disk may say CLOSED: it is made to say OPEN before any write. */
		change->record_unsure = 1;

		/* Without room, or after a failure that passes, it is tried again in a while; anything else waits to be asked. */
		if (passing != 0) {
			change_back_off(change, changes->options.retry_ms, changes->options.retry_ms * CHANGE_BACKOFF_MOST);
			change->disk_due_ms = change->due_ms;
		} else {
			change->blocked = error;
			change->unflushed = 1;
		}
		rf_change_answer_all(change, error, answers);

		(void)pthread_mutex_unlock(&changes->lock);

		return error;
	}

	/* What this file replaced can go, now that it is durable. */
	(void)pthread_mutex_lock(&changes->lock);

	change->record_unsure = 0;
	change->closed_epoch = epoch;
	change_drop_over(change);
	(void)pthread_cond_broadcast(&changes->wake);

	(void)pthread_mutex_unlock(&changes->lock);

	/* Succeeded: the change is durable and whole. */
	return 0;
}

/*
 * One round: compares the server's file, writes what differs, sets the size,
 * and closes or flushes.  Returns 1 when the change was freed.
 */
static int
change_send(
	struct change_sender *sender,
	struct rf_change *change)
{
	struct rf_changes *changes;
	struct rf_info info;
	struct stat status;
	uint64_t size;
	uint64_t epoch;
	int closed;
	int looked;
	int error;
	int freed;

	changes = sender->changes;

	/* The release this round sends. */
	(void)pthread_mutex_lock(&changes->lock);

	epoch = change->epoch;

	(void)pthread_mutex_unlock(&changes->lock);

	looked = fstat(change->descriptor, &status);
	if (looked != 0) {
		freed = change_failed(sender, change, epoch, EIO);
		return freed;
	}
	size = (uint64_t)status.st_size;
	rf_change_fit(change, size);

	closed = 0;
	memset(&info, 0, sizeof(info));
	error = change_open(changes, change);
	if (error == 0)
		error = rf_change_send_units(sender, change, size);
	if (error == 0 && change->server_size != size)
		error = change_resize(changes, change, size);
	if (error == 0)
		error = change_finish(changes, change, size, epoch, &info, &closed);
	if (error != 0) {
		freed = change_failed(sender, change, epoch, error);
		return freed;
	}

	freed = change_done(sender, change, epoch, &info, closed);
	return freed;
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
static int
change_open(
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
		error = change_look(changes, change, &info);
		if (error != 0)
			return error;
	}

	/* The server's file must be the one the change knows; nothing was written, so nothing is taken from it. */
	rf_version_of(&info, &version);
	same = change_same(changes, change, &version);
	if (info.kind != RF_KIND_FILE || same == 0)
		return ESTALE;

	/* A time asked for earlier was taken after all. */
	if (change->timed != 0) {
		change->edit->seen = version;
		change->timed = 0;
		error = change_save(changes, change);
		if (error != 0)
			return error;
	}

	/* Succeeded: the file is open, in a version the change knows. */
	return 0;
}

/* Cuts or lengthens the server's file to the size of the local one. */
static int
change_resize(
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
	error = change_save(changes, change);
	if (error != 0) {
		change->edit->sending = 0;
		return error;
	}

	/* Succeeded: the record says so. */
	return 0;
}

/*
 * Ends a round: a flush while programs may still write and the server flushes
 * to its disk, else a close; then a look at the file by its name, which must
 * agree with what was written before the version is taken or the time set.
 * *closed says that the server's file is closed and info is what it is now.
 */
static int
change_finish(
	struct rf_changes *changes,
	struct rf_change *change,
	uint64_t size,
	uint64_t epoch,
	struct rf_info *info,
	int *closed)
{
	const struct rf_backend *backend;
	struct rf_turn turn;
	struct rf_info timed;
	struct rf_info last;
	struct rf_version version;
	struct timespec modified;
	unsigned can;
	int modifying;
	int other;
	int same;
	int final;
	int error;

	backend = rf_server_backend(changes->options.server);
	can = change_can(changes);

	(void)pthread_mutex_lock(&changes->lock);

	modifying = change->modifiers > 0;

	(void)pthread_mutex_unlock(&changes->lock);

	/* The server takes what was written. */
	error = rf_change_enter(changes, change, &turn, 0);
	if (error != 0)
		return error;
	error = backend->flush(turn.object, &turn.call, change->file);
	rf_change_leave_call(changes, change, &turn, error);
	if (error != 0) {
		rf_change_forget(change);
		change->server_size = CHANGE_UNKNOWN;
		return error;
	}

	/* A file still being written stays open, with the version the name shows now. */
	if (modifying != 0 && (can & RF_CAN_FLUSH) != 0) {
		error = change_look(changes, change, info);
		if (error != 0)
			return error;
		if (info->kind != RF_KIND_FILE || info->size != size) {
			change->written = 0;
			return EIO;
		}

		/* A name that leads to another file is another's, and so is any difference when nothing was written. */
		rf_version_of(info, &version);
		other = (version.known & change->edit->seen.known & RF_INFO_ID) != 0 && version.id != change->edit->seen.id;
		same = change_same(changes, change, &version);
		if (other != 0 || (change->written == 0 && same == 0)) {
			change->written = 0;
			return ESTALE;
		}

		change->edit->seen = version;
		change->edit->sending = 0;
		change->written = 0;
		change->timed = 0;
		change->server_size = size;
		error = change_save(changes, change);
		return error;
	}

	/* The close reports what the server could not keep; it lets go of the file whatever it says. */
	error = rf_change_enter(changes, change, &turn, 0);
	if (error != 0)
		return error;
	memset(&last, 0, sizeof(last));
	error = backend->close_file(turn.object, &turn.call, change->file, &last);
	change->file = NULL;
	rf_change_leave_call(changes, change, &turn, error);
	if (error != 0) {
		/* A close that failed may still tell what the handle held. */
		change_take_close(changes, change, &last);
		rf_change_forget(change);
		change->server_size = CHANGE_UNKNOWN;
		return error;
	}
	if (last.kind != RF_KIND_FILE || last.size != size) {
		rf_change_forget(change);
		change->server_size = CHANGE_UNKNOWN;
		return EIO;
	}
	rf_version_of(&last, &version);
	same = change_same(changes, change, &version);
	if (change->written == 0 && same == 0)
		return ESTALE;

	/* What the closed handle held is the change's own: kept before anything else can fail. */
	change->edit->seen = version;
	change->edit->sending = 0;
	change->written = 0;
	change->timed = 0;
	change->server_size = size;
	error = change_save(changes, change);
	if (error != 0)
		return error;

	/* The file by its name must be the one closed, before anything is done to it. */
	error = change_look(changes, change, info);
	if (error == 0)
		error = change_checked(changes, change, info, size);
	if (error != 0) {
		rf_change_forget(change);
		return error;
	}

	/* The time the programs saw, when this is the last round; a server that refuses keeps its own. */
	(void)pthread_mutex_lock(&changes->lock);

	final = change->modifiers == 0 && change->epoch == epoch;
	modified = change->modified;

	(void)pthread_mutex_unlock(&changes->lock);

	if ((can & RF_CAN_TIME) != 0 && final != 0) {
		memset(&timed, 0, sizeof(timed));
		timed.known = RF_INFO_MODIFIED;
		timed.modified = modified;
		error = rf_change_enter(changes, change, &turn, 0);
		if (error != 0)
			return error;

		/* Whether it was taken is told by the look, this one or a later one. */
		change->timed = 1;
		change->timed_at = modified;
		error = backend->set(turn.object, &turn.call, change->edit->path, RF_SET_MODIFIED, &timed);
		rf_change_leave_call(changes, change, &turn, error);

		error = change_look(changes, change, info);
		if (error == 0)
			error = change_checked(changes, change, info, size);
		if (error != 0) {
			rf_change_forget(change);
			return error;
		}
	}

	/* The server's file is whole, and this is its version. */
	rf_version_of(info, &change->edit->seen);
	change->timed = 0;
	*closed = 1;
	error = change_save(changes, change);

	/* Succeeded when the record took it: the round reached the end. */
	return error;
}

/* Looks at the server's file of a change by its name. */
static int
change_look(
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
static int
change_same(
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
static int
change_checked(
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
	same = change_same(changes, change, &version);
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
static void
change_take_close(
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
	(void)change_save(changes, change);
}

/* Saves the record of a change the caller has. */
static int
change_save(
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
 * After a round that reached its end: the fsyncs it covered are answered, and
 * a change with nothing more to send is told and ended.  Returns 1 when it was
 * freed.
 */
static int
change_done(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t epoch,
	const struct rf_info *info,
	int closed)
{
	struct rf_changes *changes;
	struct change_waiter **link;
	struct change_waiter *waiter;
	struct timespec modified;
	struct timespec changed;
	int final;
	int freed;
	int error;

	changes = sender->changes;

	/* The fsyncs that were there when the round began are answered, and all of them when it was the last. */
	(void)pthread_mutex_lock(&changes->lock);

	change->interval_ms = 0;
	change->eio_tries = 0;
	change->cursor = 0;
	final = closed != 0 && change->modifiers == 0 && change->epoch == epoch && change->closed_epoch == epoch;
	for (link = &change->waiters; *link != NULL;) {
		waiter = *link;
		if (waiter->durable != 0 || final != 0) {
			*link = waiter->next;
			rf_change_answer(waiter, 0, &sender->answers);
		} else {
			link = &waiter->next;
		}
	}
	modified = change->modified;
	changed = change->changed;

	(void)pthread_mutex_unlock(&changes->lock);

	if (final == 0)
		return 0;

	changes->options.stored(changes->options.context, change->node, info, &modified, &changed);

	/* The last one to use it ends it; else the record says that the server has it. */
	(void)pthread_mutex_lock(&changes->lock);

	/* What was released while the end was told is sent in another round. */
	if (change->epoch != epoch || change->modifiers != 0) {
		(void)pthread_mutex_unlock(&changes->lock);
		return 0;
	}
	change->sent = 1;
	change->since_ms = 0;

	/* The fsyncs that came while the end was told have nothing more to wait for. */
	rf_change_answer_all(change, 0, &sender->answers);
	freed = change->users == 0 && change->wanted == 0;
	if (freed != 0)
		change->ending = 1;

	(void)pthread_mutex_unlock(&changes->lock);

	if (freed != 0) {
		freed = rf_change_put_away(changes, change, &sender->answers);
		return freed;
	}

	change->edit->phase = RF_EDIT_SENT;
	error = rf_edits_save(changes->options.edits, change->edit);
	if (error != 0) {
		(void)pthread_mutex_lock(&changes->lock);

		change->record_unsure = 1;

		(void)pthread_mutex_unlock(&changes->lock);
	}

	return 0;
}

/*
 * After a round that stopped: a yield is taken up again, a failure that
 * passes waits, and anything else blocks the change, unless it was released
 * again while the round ran, which is one more try.  The fsyncs hear what
 * happened.  The bytes and the record stay in every case.
 */
static int
change_failed(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t epoch,
	int error)
{
	struct rf_changes *changes;
	struct change_waiter **link;
	struct change_waiter *waiter;
	int64_t now_ms;
	int64_t first_ms;
	int64_t most_ms;
	int passing;
	int told;

	changes = sender->changes;
	now_ms = rf_change_now_ms();

	/* A backend's answer is taken as one of the errno values the framework knows. */
	if (error == ECANCELED)
		error = CHANGE_LATER;
	if (error > 0 && error != ESTALE && error != ENETUNREACH && error != ENOTCONN && error != ETIMEDOUT)
		error = rf_error_shown(error);

	(void)pthread_mutex_lock(&changes->lock);

	if (error == CHANGE_YIELD) {
		change->due_ms = now_ms;
	} else if (error == CHANGE_LATER) {
		change->due_ms = now_ms + CHANGE_STANDING_MS;
	} else {
		passing = error == ENOTCONN || error == ENETUNREACH || error == ETIMEDOUT || error == EBUSY ||
			  error == CHANGE_DISK_FULL;
		if (error == EIO && change->eio_tries < CHANGE_EIO_MOST) {
			change->eio_tries++;
			passing = 1;
		}
		told = error;
		if (error == CHANGE_DISK_FULL)
			told = ENOSPC;
		if (passing != 0) {
			/* The wait doubles, up to its longest; a held file waits longer. */
			first_ms = changes->options.retry_ms;
			most_ms = changes->options.retry_ms * CHANGE_BACKOFF_MOST;
			if (error == EBUSY) {
				first_ms = changes->options.retry_ms * CHANGE_HELD_FIRST;
				most_ms = changes->options.retry_ms * CHANGE_HELD_MOST;
			}
			change_back_off(change, first_ms, most_ms);
		} else {
			if (change->epoch != epoch) {
				change->due_ms = now_ms;
			} else {
				change->blocked = error;
			}
			if (told == ESTALE)
				told = EIO;
		}

		/* A lost connection is waited out once, so that a change of network does not fail a save. */
		for (link = &change->waiters; *link != NULL;) {
			waiter = *link;
			if (error == ENOTCONN && waiter->lost == 0) {
				waiter->lost = 1;
				link = &waiter->next;
				continue;
			}
			*link = waiter->next;
			if (error == ENOTCONN)
				told = ENETUNREACH;
			rf_change_answer(waiter, told, &sender->answers);
		}
	}

	(void)pthread_mutex_unlock(&changes->lock);

	/*
	 * A round that stopped holds nothing open: the next one opens the file and
	 * compares it again.  After a mere stop the hashes are still good.
	 */
	change_drop_file(changes, change, error == CHANGE_YIELD || error == CHANGE_LATER || error == CHANGE_DISK_FULL);

	return 0;
}

/*
 * Lets go of the server's file of a change, closing it when its connection
 * still stands and taking the version the close tells.  keep: nothing went
 * wrong with what was sent, and the hashes stay good when the close does.
 */
static void
change_drop_file(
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
		change_take_close(changes, change, &info);
	}

	/* A file that could not be closed goes with its connection. */
	change->file = NULL;
	change->written = 0;
	if (error == 0 && keep != 0)
		change->known = 1;
	else
		rf_change_forget(change);
}

/*
 * Ends a change the server has, or that nobody wants, that no content uses;
 * the caller has it and set ending.  Returns 1 when it was freed; a failure to
 * put it away keeps it, to be tried later.
 */
int
rf_change_put_away(
	struct rf_changes *changes,
	struct rf_change *change,
	struct change_waiter **answers)
{
	struct rf_version version;
	const struct rf_version *kept;
	uint64_t node;
	int error;

	change_drop_file(changes, change, 0);

	/* The bytes of a change the server has become a copy of the cache. */
	kept = NULL;
	if (change->sent != 0 && change->unwanted == 0) {
		version = change->edit->seen;
		kept = &version;
	}

	error = rf_edits_end(changes->options.edits, change->edit, kept);
	if (error != 0) {
		/* The record may say SENT now: it is made to say OPEN before any write. */
		(void)pthread_mutex_lock(&changes->lock);

		change->record_unsure = 1;
		change->ending = 0;
		change_back_off(change, changes->options.retry_ms, changes->options.retry_ms * CHANGE_BACKOFF_MOST);
		(void)pthread_cond_broadcast(&changes->wake);

		(void)pthread_mutex_unlock(&changes->lock);

		return 0;
	}
	change->edit = NULL;
	node = change->node;

	(void)pthread_mutex_lock(&changes->lock);

	rf_change_unlink(changes, change);
	rf_change_answer_all(change, 0, answers);
	(void)pthread_cond_broadcast(&changes->wake);

	(void)pthread_mutex_unlock(&changes->lock);

	rf_change_free(change);
	changes->options.ended(changes->options.context, node);

	/* Succeeded: the change is gone. */
	return 1;
}

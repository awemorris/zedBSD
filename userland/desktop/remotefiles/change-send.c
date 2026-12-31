/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The senders of the changes (change-internal.h): which change is taken next,
 * one round of its sending, and what a failure leaves.  The handle on the
 * server's file and its version are change-file.c's; a handle left to be
 * closed is closed before anything else is sent through the server's file.
 *
 * A round first reads from the server what of its file is not known, and cuts a
 * file that is longer than the local one before anything is written, so that
 * each unit changes for one reason at a time.  What a file grew by past the
 * server's end is sent before anything is written over what was there, so that
 * a server without room for it keeps what it had.
 * A file that stays open and grows is sent every grow_ms, only what it has past
 * the server's end in whole units; it is never blocked by that.
 *
 * A change whose bytes the disk here may have lost is never sent again.  The
 * bytes are flushed before they are sent, the units of a growing file too.
 */

#include "userland/desktop/remotefiles/change-internal.h"

#include <sys/stat.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static void change_back_off(struct rf_change *change, int64_t first_ms, int64_t most_ms);
static int change_trusted(int error);
static int change_wants_send(const struct rf_change *change);
static void change_drop_over(struct rf_change *change);
static struct rf_change *change_pick(struct rf_changes *changes, int connected, int64_t now_ms, int64_t *wake_ms, enum change_job *job);
static int change_grows(const struct rf_changes *changes, const struct rf_change *change, int connected);
static void change_tell(struct rf_changes *changes, struct rf_change *change);
static int change_run(struct change_sender *sender, struct rf_change *change, enum change_job job, int connected);
static void change_grow(struct change_sender *sender, struct rf_change *change);
static int change_flush(struct rf_changes *changes, struct rf_change *change, struct change_waiter **answers);
static int change_grown(struct rf_changes *changes, struct rf_change *change);
static int change_send(struct change_sender *sender, struct rf_change *change);
static int change_finish(struct rf_changes *changes, struct rf_change *change, uint64_t size, uint64_t epoch, struct rf_info *info, int *closed);
static int change_set_time(struct rf_changes *changes, struct rf_change *change, const struct timespec *modified);
static int change_done(struct change_sender *sender, struct rf_change *change, uint64_t epoch, const struct rf_info *info, int closed);
static int change_failed(struct change_sender *sender, struct rf_change *change, uint64_t epoch, int error);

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

/* Tells whether what the server took before a round stopped so did arrive. */
static int
change_trusted(
	int error)
{
	if (error == CHANGE_YIELD || error == CHANGE_LATER || error == CHANGE_DISK_FULL)
		return 1;
	if (error == ETIMEDOUT || error == ECANCELED || error == EBUSY)
		return 1;

	/* Anything else may have left the server's file otherwise. */
	return 0;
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

	/* A handle one of them still has is the newer one's to close, for the version it tells. */
	rf_change_inherit(change);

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
	enum change_job job;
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
		change = change_pick(changes, connected, now_ms, &wake_ms, &job);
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
		if (job == CHANGE_JOB_PUT_AWAY)
			change->ending = 1;

		(void)pthread_mutex_unlock(&changes->lock);

		freed = change_run(sender, change, job, connected);
		if (freed == 0) {
			change_tell(changes, change);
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
 * Chooses the change a sender takes next and what to do with it: one with an
 * fsync first, then a handle left to be closed, then what has waited longest,
 * and last a growing file; NULL when there is none, with *wake_ms made earlier
 * when one becomes due.  The lock is held.
 */
static struct rf_change *
change_pick(
	struct rf_changes *changes,
	int connected,
	int64_t now_ms,
	int64_t *wake_ms,
	enum change_job *job)
{
	struct rf_change *change;
	struct rf_change *grower;
	struct rf_change *best;
	struct change_waiter *waiter;
	enum change_job what;
	enum change_job best_job;
	int best_rank;
	int rank;
	int waiting;
	int disk;
	int net;
	int round;
	int growing;
	int closing;
	int telling;
	int end;

	best = NULL;
	grower = NULL;
	best_job = CHANGE_JOB_ROUND;
	best_rank = 0;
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

		/* A handle left open, or one of what is to be put away, is closed first; a held one is the newer one's. */
		closing = connected != 0 && change->file != NULL && change->held_by == NULL && (change->leaving != 0 || end != 0);
		if (closing != 0 && change->leave_due_ms > now_ms) {
			if (change->leave_due_ms < *wake_ms)
				*wake_ms = change->leave_due_ms;
			closing = 0;
		}

		/* It is put away only with nothing open, unless the connection is gone. */
		if (end != 0 && change->file != NULL && connected != 0)
			end = 0;

		/* One whose record found no room waits its time whole. */
		if (end == 0 && change->disk_due_ms > now_ms) {
			if (change->disk_due_ms < *wake_ms)
				*wake_ms = change->disk_due_ms;
			continue;
		}
		disk = 0;
		net = 0;
		round = 0;
		waiting = 0;
		telling = 0;
		if (end == 0 && change->unwanted == 0 && change->sent == 0 && change->unflushed == 0 && change->doubtful == 0) {
			/* The disk's part needs no connection and waits for no time. */
			disk = change->modifiers == 0 && change->epoch != change->closed_epoch;
			for (waiter = change->waiters; waiter != NULL; waiter = waiter->next) {
				waiting = 1;
				if (waiter->durable == 0)
					disk = 1;
			}
			net = change_wants_send(change);
			round = disk;
			if (disk == 0 && net != 0 && connected == 0) {
				/* No round will run while the server is gone: a part left there is told now. */
				change->offline = 1;
				telling = change->partial != 0 && change->told_partial == 0;
			} else if (disk == 0 && net != 0 && change->due_ms > now_ms) {
				if (change->due_ms < *wake_ms)
					*wake_ms = change->due_ms;
			} else if (net != 0) {
				round = 1;
			}
		}
		if (end != 0) {
			if (change->due_ms > now_ms) {
				if (change->due_ms < *wake_ms)
					*wake_ms = change->due_ms;
				continue;
			}
			what = CHANGE_JOB_PUT_AWAY;
		} else if (round != 0 && (waiting != 0 || closing == 0)) {
			what = CHANGE_JOB_ROUND;
		} else if (closing != 0) {
			what = CHANGE_JOB_CLOSE;
			waiting = change->waiters != NULL;
		} else if (telling != 0) {
			what = CHANGE_JOB_TELL;
		} else {
			continue;
		}

		/* An fsync goes first, then a close, then what has waited longest. */
		rank = 0;
		if (what == CHANGE_JOB_CLOSE)
			rank = 1;
		if (waiting != 0)
			rank = 2;
		if (best != NULL && best_rank > rank)
			continue;
		if (best != NULL && best_rank == rank && best->since_ms <= change->since_ms)
			continue;
		best = change;
		best_rank = rank;
		best_job = what;
	}
	*job = best_job;
	if (best == NULL && grower != NULL) {
		best = grower;
		*job = CHANGE_JOB_GROW;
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

	/* A handle left to be closed is closed before anything more is written. */
	if (change->leaving != 0)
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
	enum change_job job,
	int connected)
{
	struct rf_changes *changes;
	int go;
	int error;
	int freed;

	changes = sender->changes;
	if (job == CHANGE_JOB_PUT_AWAY) {
		freed = rf_change_put_away(changes, change, &sender->answers);
		return freed;
	}
	if (job == CHANGE_JOB_GROW) {
		change_grow(sender, change);
		return 0;
	}
	if (job == CHANGE_JOB_CLOSE) {
		(void)rf_change_close_left(changes, change);
		return 0;
	}
	if (job == CHANGE_JOB_TELL)
		return 0;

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
 * Sends what a file still being written has grown past what the server has, up
 * to its last whole unit, without a flush, a close or a time.  A server's file
 * that is not the one known is left for the release to find.  The caller has
 * the change.
 */
static void
change_grow(
	struct change_sender *sender,
	struct rf_change *change)
{
	struct rf_changes *changes;
	struct stat status;
	uint64_t size;
	uint64_t whole;
	int looked;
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
	whole = size / RF_UNIT * RF_UNIT;
	if (change->size_low == change->size_high && whole <= change->size_low)
		return;

	/*
	 * There are units to send, so the file was written and the change is not
	 * thrown away as unused: the older one's handle is taken and closed first.
	 */
	(void)pthread_mutex_lock(&changes->lock);

	rf_change_inherit(change);

	(void)pthread_mutex_unlock(&changes->lock);

	if (change->leaving != 0) {
		error = rf_change_close_left(changes, change);
		if (error != 0)
			return;
	}

	/* Only bytes on the disk are sent: what was not written back may be lost before it is read. */
	error = change_flush(changes, change, &sender->answers);
	if (error != 0)
		return;

	rf_change_fit(change, size);
	error = rf_change_open_file(changes, change);
	if (error == 0)
		error = rf_change_learn(sender, change, size, 1);
	if (error == 0 && change->size_low == change->size_high)
		error = rf_change_send_grown(sender, change, change->size_low, whole, 1);

	/* What was written whole is checked before the handle is kept; a partial sending closes it. */
	if (error == 0 && change->written != 0)
		error = change_grown(changes, change);
	if (error == 0 || (error == CHANGE_YIELD && change->written == 0))
		return;

	/* Somebody else's file: nothing more until the next write; the release finds it. */
	if (error == ESTALE) {
		(void)pthread_mutex_lock(&changes->lock);

		change->grow_off = 1;

		(void)pthread_mutex_unlock(&changes->lock);
	}
	rf_change_leave_file(changes, change, change_trusted(error));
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

/* Takes the version the open file tells after a growing file got its units, and checks the name; returns 0 or why not. */
static int
change_grown(
	struct rf_changes *changes,
	struct rf_change *change)
{
	struct rf_info info;
	int error;

	error = rf_change_look_handle(changes, change);
	if (error != 0)
		return error;
	error = rf_change_save_record(changes, change);
	if (error != 0)
		return error;

	/* Succeeded when the name leads to the file that was written. */
	error = rf_change_check_name(changes, change, change->size_low, &info);
	return error;
}

/*
 * Tells the user of a change the caller has what is the matter with it, when
 * that differs from what was told before: it is blocked, the disk may have
 * lost bytes of it, or it waits after a failure or for the server with a part
 * of it there.  That nothing is the matter any more is told once a round has
 * reached its end; a round under way or given up proves nothing.
 */
static void
change_tell(
	struct rf_changes *changes,
	struct rf_change *change)
{
	struct rf_change_state state;
	int stuck;
	int nothing;
	int same;

	(void)pthread_mutex_lock(&changes->lock);

	/* What the list says of the server's file, from the record the caller has. */
	change->partial = change->edit->sending;
	if (changes->halting != 0 || change->held_by != NULL || change->unwanted != 0) {
		(void)pthread_mutex_unlock(&changes->lock);
		return;
	}

	memset(&state, 0, sizeof(state));
	state.node = change->node;
	stuck = change->blocked != 0 || change->doubtful != 0 || change->failed != 0 || change->offline != 0;
	if (change->sent == 0 && stuck != 0) {
		state.error = change->blocked;
		state.partial = change->partial;
		state.doubtful = change->doubtful;
	}
	nothing = state.error == 0 && state.partial == 0 && state.doubtful == 0;
	if (nothing != 0 && change->sent == 0 && change->went_through == 0) {
		(void)pthread_mutex_unlock(&changes->lock);
		return;
	}
	change->went_through = 0;
	same = state.error == change->told_error && state.partial == change->told_partial && state.doubtful == change->told_doubtful;
	change->told_error = state.error;
	change->told_partial = state.partial;
	change->told_doubtful = state.doubtful;

	(void)pthread_mutex_unlock(&changes->lock);

	if (same != 0 || changes->options.troubled == NULL)
		return;

	/* The path is the caller's while it has the change. */
	state.path = change->edit->path;
	changes->options.troubled(changes->options.context, &state);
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
 * One round: compares the server's file, writes what the file grew by and then
 * what differs, sets the size, and closes or flushes.  Returns 1 when the
 * change was freed.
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

	/* The release this round sends; a handle an older one it holds still has is taken over. */
	(void)pthread_mutex_lock(&changes->lock);

	epoch = change->epoch;
	change->failed = 0;
	rf_change_inherit(change);

	(void)pthread_mutex_unlock(&changes->lock);

	/* A handle left to be closed is closed before anything else is done with the server's file. */
	if (change->leaving != 0) {
		error = rf_change_close_left(changes, change);
		if (error != 0) {
			freed = change_failed(sender, change, epoch, CHANGE_LATER);
			return freed;
		}
	}

	looked = fstat(change->descriptor, &status);
	if (looked != 0) {
		freed = change_failed(sender, change, epoch, EIO);
		return freed;
	}
	size = (uint64_t)status.st_size;
	rf_change_fit(change, size);

	closed = 0;
	memset(&info, 0, sizeof(info));
	error = rf_change_open_file(changes, change);
	if (error == 0)
		error = rf_change_learn(sender, change, size, 0);

	/* A longer file is cut first. */
	if (error == 0 && change->size_low == change->size_high && change->size_low > size) {
		change->restore_size = CHANGE_UNKNOWN;
		error = rf_change_resize_file(sender, change, size);
	}

	/* What the file grew by goes first; without room for it, what was there is still as it was. */
	if (error == 0 && change->size_low == change->size_high && change->size_low < size)
		error = rf_change_send_grown(sender, change, change->size_low, size, 0);
	if (error == 0)
		error = rf_change_send_units(sender, change, size);
	if (error == 0 && (change->size_low != size || change->size_high != size)) {
		/* The file is cut only after another look, so that what another appended meanwhile is not cut off. */
		error = rf_change_look_handle(changes, change);
		if (error == 0) {
			change->restore_size = CHANGE_UNKNOWN;
			error = rf_change_resize_file(sender, change, size);
		}
	}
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
 * Ends a round: a flush, then, while programs may still write and the server
 * flushes to its disk, a look at the open file, else a close, after the time
 * the programs saw was set on the open file in the last round.  The version
 * the file told is taken, and the name must show it.  *closed says that the
 * server's file is closed and info is what the name shows.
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
	struct timespec modified;
	unsigned can;
	int modifying;
	int final;
	int error;

	backend = rf_server_backend(changes->options.server);
	can = rf_change_can(changes);

	(void)pthread_mutex_lock(&changes->lock);

	modifying = change->modifiers > 0;

	(void)pthread_mutex_unlock(&changes->lock);

	/* The server takes what was written. */
	error = rf_change_enter(changes, change, &turn, rf_change_flush_ms(changes, change), 0);
	if (error != 0)
		return error;
	error = backend->flush(turn.object, &turn.call, change->file);
	rf_change_leave_call(changes, change, &turn, error);
	if (error != 0) {
		/*
		 * A flush that was only late, or given up, says nothing against what
		 * was sent: the next one asks again.  Else the server may not keep it,
		 * and it is not read back before all of it was sent and flushed.
		 */
		if (error != ETIMEDOUT && error != ECANCELED) {
			rf_change_forget(change);
			change->resend = 1;
		}
		return error;
	}
	change->loose = 0;
	change->resend = 0;

	/* A file still being written stays open, with the version it tells now. */
	if (modifying != 0 && (can & RF_CAN_FLUSH) != 0) {
		error = rf_change_look_handle(changes, change);
		if (error != 0)
			return error;
		change->edit->sending = 0;
		change->restore_size = CHANGE_UNKNOWN;
		error = rf_change_save_record(changes, change);
		if (error != 0)
			return error;
		error = rf_change_check_name(changes, change, size, info);
		if (error != 0)
			rf_change_forget(change);
		return error;
	}

	/* The time the programs saw goes on the open file when this is the last round: nothing is done to a closed one. */
	(void)pthread_mutex_lock(&changes->lock);

	final = change->modifiers == 0 && change->epoch == epoch;
	modified = change->modified;

	(void)pthread_mutex_unlock(&changes->lock);

	if ((can & RF_CAN_TIME) != 0 && final != 0) {
		error = change_set_time(changes, change, &modified);
		if (error != 0)
			return error;
	}

	/* The close reports what the server could not keep; one that could not be made leaves the file open. */
	error = rf_change_close_file(changes, change);
	if (error != 0) {
		if (change->file == NULL)
			rf_change_forget(change);
		return error;
	}

	/* What the closed handle held is the change's own: kept before anything else can fail. */
	change->edit->sending = 0;
	change->restore_size = CHANGE_UNKNOWN;
	error = rf_change_save_record(changes, change);
	if (error != 0)
		return error;

	/* The file by its name must be the one closed. */
	error = rf_change_check_name(changes, change, size, info);
	if (error != 0) {
		rf_change_forget(change);
		return error;
	}

	/* Succeeded: the server's file is whole, and the name leads to it. */
	*closed = 1;
	return 0;
}

/*
 * Sets the modification time the programs saw on the open file, before it is
 * closed.  A server that refuses keeps its own time; an error is returned only
 * for what must stop the round.
 */
static int
change_set_time(
	struct rf_changes *changes,
	struct rf_change *change,
	const struct timespec *modified)
{
	const struct rf_backend *backend;
	struct rf_turn turn;
	struct rf_info timed;
	int error;

	/*
	 * The setting of the time changes the file: a handle that wrote nothing
	 * must still be the change's own, and the record says so first.
	 */
	error = rf_change_begin_write(changes, change, change->size_low);
	if (error != 0)
		return error;
	memset(&timed, 0, sizeof(timed));
	timed.known = RF_INFO_MODIFIED;
	timed.modified = *modified;
	backend = rf_server_backend(changes->options.server);
	error = rf_change_enter(changes, change, &turn, changes->options.patience_ms, 0);
	if (error != 0)
		return error;
	change->written = 1;
	error = backend->set_file(turn.object, &turn.call, change->file, RF_SET_MODIFIED, &timed);
	rf_change_leave_call(changes, change, &turn, error);

	/* Succeeded: whatever the server answered about the time, the close tells the truth. */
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
	change->went_through = 1;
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
 * happened.  A change blocked for another reason than another's writing has
 * what its file grew by cut off again.  The bytes and the record stay in
 * every case.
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
	int blocking;
	int restored;
	int told;

	changes = sender->changes;
	now_ms = rf_change_now_ms();

	/* A backend's answer is taken as one of the errno values the framework knows. */
	if (error == ECANCELED)
		error = CHANGE_LATER;
	if (error > 0 && error != ESTALE && error != ENETUNREACH && error != ENOTCONN && error != ETIMEDOUT)
		error = rf_error_shown(error);

	(void)pthread_mutex_lock(&changes->lock);

	blocking = 0;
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
			change->failed = 1;
		} else {
			if (change->epoch != epoch) {
				change->due_ms = now_ms;
			} else {
				change->blocked = error;
				blocking = 1;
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

	/* A change that stops gives the server back what it had, unless another wrote there. */
	if (blocking != 0 && error != ESTALE) {
		restored = rf_change_restore(sender, change);
		if (restored == ESTALE) {
			(void)pthread_mutex_lock(&changes->lock);

			/* A release meanwhile has it tried again. */
			if (change->blocked != 0)
				change->blocked = ESTALE;

			(void)pthread_mutex_unlock(&changes->lock);
		}
	}

	/*
	 * A round that stopped writes no more through its handle: it is closed,
	 * and the next round opens the file and compares it again.  After a mere
	 * stop the hashes are still good.
	 */
	rf_change_leave_file(changes, change, change_trusted(error));

	return 0;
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

	/* A handle still here goes with its connection, or with the halt, which waits for none. */
	change->file = NULL;
	change->leaving = 0;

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

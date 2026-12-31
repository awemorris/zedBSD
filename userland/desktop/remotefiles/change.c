/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changed files of one mount (change.h): how a change begins, is used, is
 * synced and ends, the list of them, the fsyncs that wait, and the halt.
 *
 * A change holds one rf_edit: the bytes and the record on the disk.  Sender
 * threads (change-send.c) take one change at a time, make what was released
 * durable (CLOSED), compare the server's file with the version the change
 * knows, and write the units of 64 KiB whose hash differs from what the
 * server is known to have (change-units.c), through the handle and the
 * version of change-file.c.  A change ends only when the server has it, and a
 * record says so before the bytes leave the directory; every failure leaves
 * the bytes and the record, and the change waits to be tried again or stays
 * blocked.  After a failure of the disk here that may have lost bytes, the
 * change is never sent again: it stays blocked until the file is saved again
 * from empty.
 */

#include "userland/desktop/remotefiles/change-internal.h"

#include <sys/stat.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int change_make_wake(pthread_cond_t *wake);
static int change_read_only(struct rf_changes *changes);
static int change_comparable(const struct rf_version *version);
static struct rf_change *change_new(uint64_t node);
static struct rf_change *change_lookup(struct rf_changes *changes, uint64_t node);
static int change_path_taken(struct rf_changes *changes, uint64_t node, const char *path);
static int change_left_sending(struct rf_changes *changes, const char *path);
static void change_link(struct rf_changes *changes, struct rf_change *change);
static int change_take(struct rf_changes *changes, struct rf_change *change, int64_t timeout_ms);
static void change_give_up_call(struct rf_changes *changes, struct rf_change *change);
static void change_release(struct rf_change *change);
static void change_discard(struct rf_changes *changes, struct rf_change *change, struct change_waiter **answers);
static int change_record_open(struct rf_changes *changes, struct rf_change *change);
static void *change_watch_main(void *argument);
static void change_settle(struct rf_changes *changes, int put_away);
static void change_join_threads(struct rf_changes *changes);

/*
 * Gives the numbers a mount uses, and zeroes the rest.
 */
void
rf_changes_defaults(
	struct rf_changes_options *options)
{
	/* The fields the caller fills start empty. */
	memset(options, 0, sizeof(*options));

	/* Two senders, so that an fsync is not behind a long send. */
	options->senders = 2U;

	/* The times in milliseconds. */
	options->patience_ms = 20000;
	options->hash_ms = 10000;
	options->sync_ms = 45000;
	options->still_ms = 15000;
	options->retry_ms = 1000;
	options->grow_ms = 10000;
}

/*
 * Starts the senders.  What an earlier run left in the edits is counted as
 * waiting and is not sent.
 */
int
rf_changes_open(
	const struct rf_changes_options *options,
	struct rf_changes **changes)
{
	struct rf_changes *made;
	struct rf_edit *left;
	unsigned index;
	int error;

	/* The senders need a server, the edits and somebody to tell. */
	if (options->server == NULL || options->edits == NULL)
		return EINVAL;
	if (options->stored == NULL || options->ended == NULL || options->senders == 0)
		return EINVAL;
	if (options->patience_ms <= 0 || options->sync_ms <= 0 || options->retry_ms <= 0)
		return EINVAL;

	/* Makes the changes, with none yet. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->options = *options;

	/* Counts what an earlier run left. */
	for (left = rf_edits_left(options->edits); left != NULL; left = left->next)
		made->left++;

	/* The lock and the condition. */
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		free(made);
		return error;
	}
	error = change_make_wake(&made->wake);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* The places of the senders. */
	made->senders = calloc(options->senders, sizeof(*made->senders));
	if (made->senders == NULL)
		error = ENOMEM;

	/* The thread that times out the fsyncs. */
	if (error == 0) {
		error = pthread_create(&made->watcher, NULL, change_watch_main, made);
		if (error == 0)
			made->watching = 1;
	}

	/* Each sender with its buffer. */
	for (index = 0; error == 0 && index < options->senders; index++) {
		made->senders[index].changes = made;
		made->senders[index].buffer = malloc((size_t)CHANGE_BATCH * RF_UNIT);
		if (made->senders[index].buffer == NULL) {
			error = ENOMEM;
			break;
		}
		error = pthread_create(&made->senders[index].thread, NULL, rf_change_sender_main, &made->senders[index]);
		if (error == 0)
			made->started++;
	}

	/* A failure ends what started. */
	if (error != 0) {
		rf_changes_close(made);
		return error;
	}

	/* Succeeded: the senders wait for changes. */
	*changes = made;
	return 0;
}

/*
 * Stops the sending: every fsync is answered with ECANCELED, the calls under
 * way are given up, the threads end, and what was released is made durable.
 */
void
rf_changes_halt(
	struct rf_changes *changes)
{
	struct change_waiter *answers;
	struct rf_change *change;

	answers = NULL;

	/* No new work, the calls are given up and the fsyncs go. */
	(void)pthread_mutex_lock(&changes->lock);

	if (changes->halting != 0) {
		(void)pthread_mutex_unlock(&changes->lock);
		return;
	}
	changes->halting = 1;

	/* Gives up every call a sender is in, and takes every waiter. */
	for (change = changes->list; change != NULL; change = change->next) {
		if (change->turn != NULL)
			rf_server_give_up(changes->options.server, change->turn);
		rf_change_answer_all(change, ECANCELED, &answers);
	}
	(void)pthread_cond_broadcast(&changes->wake);

	(void)pthread_mutex_unlock(&changes->lock);

	rf_change_deliver(answers);

	/* The threads end, and the disk catches up. */
	change_join_threads(changes);
	change_settle(changes, 1);
}

/*
 * Frees the changes.  The files of the edits stay for the next run.
 */
void
rf_changes_close(
	struct rf_changes *changes)
{
	struct rf_change *change;
	struct rf_change *next;
	unsigned index;

	/* Ends the threads and answers what waits, if it was not done. */
	rf_changes_halt(changes);
	change_join_threads(changes);

	/* What was released after the halt is made durable too. */
	change_settle(changes, 0);

	/* Frees what is left; rf_server_stop has let go of the server's files. */
	for (change = changes->list; change != NULL; change = next) {
		next = change->next;
		rf_change_free(change);
	}

	/* Frees the senders and the rest. */
	if (changes->senders != NULL) {
		for (index = 0; index < changes->options.senders; index++)
			free(changes->senders[index].buffer);
	}
	free(changes->senders);
	(void)pthread_cond_destroy(&changes->wake);
	(void)pthread_mutex_destroy(&changes->lock);
	free(changes);
}

/*
 * Answers a MODIFY of a copy in use: the record is made durable, the bytes
 * move into the directory of the changes, and the change begins.
 */
int
rf_changes_begin(
	struct rf_changes *changes,
	uint64_t node,
	struct rf_copy *copy,
	struct rf_change **change)
{
	struct rf_change *made;
	struct rf_change *there;
	int halting;
	int read_only;
	int compared;
	int taken;
	int error;

	/* A server that takes no changes refuses at once. */
	read_only = change_read_only(changes);
	if (read_only != 0)
		return EROFS;

	/* Without a time or a count of changes, another's write could not be told from ours. */
	compared = change_comparable(&copy->version);
	if (compared == 0)
		return EROFS;

	/* The change is made before anything moves. */
	made = change_new(node);
	if (made == NULL)
		return EIO;

	/* One change of a node at a time: the kernel keeps one content of a node. */
	(void)pthread_mutex_lock(&changes->lock);

	halting = changes->halting;
	there = change_lookup(changes, node);
	taken = change_path_taken(changes, node, copy->path);

	(void)pthread_mutex_unlock(&changes->lock);

	if (halting != 0 || there != NULL || taken != 0) {
		rf_change_free(made);
		if (halting != 0)
			return ECANCELED;
		if (there != NULL)
			return EIO;
		return EBUSY;
	}

	/* The record, then the bytes leave the cache. */
	error = rf_edits_take(changes->options.edits, copy, &made->edit);
	if (error != 0) {
		rf_change_free(made);
		error = rf_change_modify_error(error);
		return error;
	}

	/* The sender's own descriptor; without one the change cannot be sent. */
	error = rf_edits_descriptor(changes->options.edits, made->edit, &made->descriptor);
	if (error != 0) {
		(void)rf_edits_end(changes->options.edits, made->edit, &made->edit->seen);
		made->edit = NULL;
		rf_change_free(made);
		error = rf_change_modify_error(error);
		return error;
	}

	/*
	 * The server's file is the version of the copy, and its units are those
	 * hashes, unless a run left a change of the path unflushed: then the server
	 * may not keep what it shows, and everything is sent.
	 */
	made->size_low = made->edit->seen.size;
	made->size_high = made->edit->seen.size;
	made->modified = made->edit->modified;
	made->changed = made->edit->changed;
	made->resend = change_left_sending(changes, made->edit->path);
	if (made->resend == 0)
		rf_change_hash_base(changes, made);
	made->users = 1U;
	made->modifiers = 1U;
	made->grow_due_ms = rf_change_now_ms() + changes->options.grow_ms;

	/* Joins the list, unless another of the node or the path joined it meanwhile. */
	(void)pthread_mutex_lock(&changes->lock);

	there = change_lookup(changes, node);
	taken = change_path_taken(changes, node, made->edit->path);
	if (there == NULL && taken == 0) {
		change_link(changes, made);
		(void)pthread_cond_broadcast(&changes->wake);
	}

	(void)pthread_mutex_unlock(&changes->lock);

	/* Nothing was written: the bytes become the copy of the version again. */
	if (there != NULL || taken != 0) {
		(void)rf_edits_end(changes->options.edits, made->edit, &made->edit->seen);
		made->edit = NULL;
		rf_change_free(made);
		if (there != NULL)
			return EIO;
		return EBUSY;
	}

	/* Succeeded: the caller uses the change. */
	*change = made;
	return 0;
}

/*
 * Answers a truncating OPEN with a change that begins as an empty file.  A
 * change of the node that was there is held back until the new one is released
 * or ends unused.
 */
int
rf_changes_begin_empty(
	struct rf_changes *changes,
	uint64_t node,
	const char *path,
	const struct rf_version *seen,
	struct rf_change **change,
	int *descriptor)
{
	struct rf_change *made;
	struct rf_change *before;
	struct rf_change *there;
	struct rf_version version;
	int opened;
	int read_only;
	int compared;
	int taken;
	int error;

	/* A server that takes no changes refuses at once. */
	read_only = change_read_only(changes);
	if (read_only != 0)
		return EROFS;

	/* Without a time or a count of changes, another's write could not be told from ours. */
	compared = change_comparable(seen);
	if (compared == 0)
		return EROFS;

	/* The change is made before anything is touched. */
	made = change_new(node);
	if (made == NULL)
		return EIO;
	made->empty = 1;

	/* Takes the change the node has, once its sender has let go of it. */
	error = 0;
	before = NULL;
	(void)pthread_mutex_lock(&changes->lock);

	for (;;) {
		if (changes->halting != 0) {
			error = ECANCELED;
			break;
		}

		/* Two changes of one path would send over each other's bytes. */
		taken = change_path_taken(changes, node, path);
		if (taken != 0) {
			error = EBUSY;
			break;
		}
		before = change_lookup(changes, node);
		if (before == NULL)
			break;

		/* One that is being put away is waited for and looked up again. */
		if (before->ending != 0) {
			rf_change_wait(changes, rf_change_now_ms() + CHANGE_POLL_MS);
			continue;
		}
		error = change_take(changes, before, CHANGE_TAKE_MS);
		if (error != 0)
			break;

		/* It may have been discarded or held by another meanwhile. */
		if (before->unwanted == 0 && before->held_by == NULL)
			break;
		rf_change_give_back(changes, before);
		before = NULL;
	}

	(void)pthread_mutex_unlock(&changes->lock);

	if (error != 0) {
		rf_change_free(made);
		return error;
	}

	/* A record that may say SENT is made to say OPEN before anything more is written. */
	if (before != NULL && before->record_unsure != 0)
		error = change_record_open(changes, before);

	/* The new record begins from the version the old change did. */
	memset(&version, 0, sizeof(version));
	opened = -1;
	if (error == 0) {
		version = *seen;
		if (before != NULL)
			version = before->edit->seen;
		error = rf_edits_make(changes->options.edits, path, &version, &made->edit, &opened);
	}

	/* What the older one had sent of the server's file is the new one's too. */
	if (error == 0 && before != NULL && before->edit->sending != 0) {
		made->edit->sending = 1;
		made->partial = 1;
		made->restore_size = before->restore_size;

		/*
		 * The newer one tells what the older one sent from another's writing
		 * by the older one's marks; without them it cannot, and stops.
		 */
		(void)rf_marks_copy(rf_edits_directory(changes->options.edits), before->edit->number, made->edit->number);
		error = rf_edits_save(changes->options.edits, made->edit);
	}

	/* The sender's own descriptor. */
	if (error == 0)
		error = rf_edits_descriptor(changes->options.edits, made->edit, &made->descriptor);

	/* A failure leaves the node as it was; an empty file nobody was given goes. */
	if (error != 0) {
		if (made->edit != NULL) {
			(void)rf_edits_end(changes->options.edits, made->edit, NULL);
			made->edit = NULL;
		}
		if (opened >= 0)
			(void)close(opened);
		rf_change_free(made);
		if (before != NULL) {
			(void)pthread_mutex_lock(&changes->lock);

			rf_change_give_back(changes, before);

			(void)pthread_mutex_unlock(&changes->lock);
		}
		error = rf_change_modify_error(error);
		return error;
	}

	/* What the older one, or one of an earlier run, could not be sure of the server keeping, this one sends too. */
	made->resend = change_left_sending(changes, path);
	if (before != NULL && before->resend != 0)
		made->resend = 1;

	/* A truncation is a change at this time, and an open with O_TRUNC counts as a MODIFY. */
	made->size_low = version.size;
	made->size_high = version.size;
	made->modified = made->edit->modified;
	made->changed = made->edit->changed;
	made->users = 1U;
	made->modifiers = 1U;
	made->grow_due_ms = rf_change_now_ms() + changes->options.grow_ms;

	/*
	 * Joins the list and holds the older one, unless another change of the
	 * path, or of the node, joined it meanwhile.
	 */
	(void)pthread_mutex_lock(&changes->lock);

	taken = change_path_taken(changes, node, path);
	there = change_lookup(changes, node);
	if (there != before)
		taken = 1;
	if (taken == 0) {
		if (before != NULL) {
			made->over = before;
			before->held_by = made;
		}
		change_link(changes, made);
	}
	if (before != NULL)
		rf_change_give_back(changes, before);
	(void)pthread_cond_broadcast(&changes->wake);

	(void)pthread_mutex_unlock(&changes->lock);

	/* The empty file nobody was given goes. */
	if (taken != 0) {
		(void)rf_edits_end(changes->options.edits, made->edit, NULL);
		made->edit = NULL;
		(void)close(opened);
		rf_change_free(made);
		return EBUSY;
	}

	/* Succeeded: the caller uses the change and owns the descriptor. */
	*change = made;
	*descriptor = opened;
	return 0;
}

/*
 * Answers another OPEN of a node that has a change, from the local bytes.
 */
int
rf_changes_join(
	struct rf_changes *changes,
	uint64_t node,
	struct rf_change **change,
	struct rf_info *info,
	int *descriptor)
{
	struct rf_change *there;
	struct stat status;
	int opened;
	int looked;
	int error;

	/* Finds the node's change and counts the caller as a user. */
	error = 0;
	(void)pthread_mutex_lock(&changes->lock);

	for (;;) {
		if (changes->halting != 0) {
			error = ECANCELED;
			break;
		}
		there = change_lookup(changes, node);
		if (there == NULL) {
			error = ENOENT;
			break;
		}

		/* One being put away is waited for: it may end, and then there is none. */
		if (there->ending == 0)
			break;
		rf_change_wait(changes, rf_change_now_ms() + CHANGE_POLL_MS);
	}
	if (error != 0) {
		(void)pthread_mutex_unlock(&changes->lock);
		return error;
	}
	there->users++;

	/* A record that may say SENT is made to say OPEN before this user writes. */
	if (there->record_unsure != 0) {
		error = change_take(changes, there, CHANGE_TAKE_MS);
		if (error == 0) {
			(void)pthread_mutex_unlock(&changes->lock);

			error = change_record_open(changes, there);

			(void)pthread_mutex_lock(&changes->lock);

			rf_change_give_back(changes, there);
		}
	}

	(void)pthread_mutex_unlock(&changes->lock);

	/* The bytes for the caller, and what they look like. */
	opened = -1;
	if (error == 0)
		error = rf_edits_descriptor(changes->options.edits, there->edit, &opened);
	if (error == 0) {
		looked = fstat(opened, &status);
		if (looked != 0)
			error = errno;
	}
	if (error != 0) {
		if (opened >= 0)
			(void)close(opened);
		rf_changes_leave(changes, there, RF_CHANGE_SAME, NULL, NULL);
		error = rf_change_modify_error(error);
		return error;
	}
	memset(info, 0, sizeof(*info));
	info->kind = RF_KIND_FILE;
	info->known = RF_INFO_MODIFIED | RF_INFO_CHANGED;
	info->size = (uint64_t)status.st_size;

	/* The times are those of the last RELEASE. */
	(void)pthread_mutex_lock(&changes->lock);

	info->modified = there->modified;
	info->changed = there->changed;

	(void)pthread_mutex_unlock(&changes->lock);

	/* Succeeded: the caller uses the change and owns the descriptor. */
	*change = there;
	*descriptor = opened;
	return 0;
}

/*
 * Answers a MODIFY of a content that joined a change: the record says OPEN,
 * durably, before the bytes change.
 */
int
rf_changes_modify(
	struct rf_changes *changes,
	struct rf_change *change)
{
	int read_only;
	int error;

	/* A server that takes no changes refuses at once. */
	read_only = change_read_only(changes);
	if (read_only != 0)
		return EROFS;

	/* Takes the change from its sender, which stops between two writes. */
	(void)pthread_mutex_lock(&changes->lock);

	error = 0;
	if (changes->halting != 0)
		error = ECANCELED;
	if (error == 0)
		error = change_take(changes, change, CHANGE_TAKE_MS);
	if (error != 0) {
		(void)pthread_mutex_unlock(&changes->lock);
		return error;
	}

	/* What another truncating open replaced takes no more writes. */
	if (change->unwanted != 0 || change->held_by != NULL) {
		rf_change_give_back(changes, change);
		(void)pthread_mutex_unlock(&changes->lock);
		return ESTALE;
	}

	(void)pthread_mutex_unlock(&changes->lock);

	/* The record says OPEN before a byte may differ from what was flushed or sent. */
	if (change->edit->phase != RF_EDIT_OPEN || change->record_unsure != 0)
		error = change_record_open(changes, change);

	(void)pthread_mutex_lock(&changes->lock);

	if (error == 0) {
		change->modifiers++;
		change->sent = 0;
		change->grow_off = 0;
		change->grow_due_ms = rf_change_now_ms() + changes->options.grow_ms;
	}
	rf_change_give_back(changes, change);

	(void)pthread_mutex_unlock(&changes->lock);

	if (error != 0) {
		error = rf_change_modify_error(error);
		return error;
	}

	/* Succeeded: the caller may write. */
	return 0;
}

/*
 * Notes that a content no longer uses a change, and what it did with it.
 */
void
rf_changes_leave(
	struct rf_changes *changes,
	struct rf_change *change,
	enum rf_change_end end,
	const struct timespec *modified,
	const struct timespec *changed)
{
	struct change_waiter *answers;

	answers = NULL;
	(void)pthread_mutex_lock(&changes->lock);

	if (change->users > 0)
		change->users--;

	if (end == RF_CHANGE_CHANGED) {
		/* A release of a changed content: what it wrote is to be sent. */
		if (change->modifiers > 0)
			change->modifiers--;
		if (modified != NULL)
			change->modified = *modified;
		if (changed != NULL)
			change->changed = *changed;
		change_release(change);
	} else if (end == RF_CHANGE_UNUSED && change->empty != 0 && change->users == 0 &&
		   change->epoch == 0 && change->unwanted == 0 && change->touched == 0) {
		/* A truncating open nobody used, with the server untouched: the old contents stand. */
		change_discard(changes, change, &answers);
	}

	/* With nobody left that could write, what was answered to MODIFY is released. */
	if (change->users == 0 && change->modifiers > 0 && change->unwanted == 0) {
		change->modifiers = 0;
		change_release(change);
	}
	(void)pthread_cond_broadcast(&changes->wake);

	(void)pthread_mutex_unlock(&changes->lock);

	rf_change_deliver(answers);
}

/*
 * Waits, through done, until the server has a change.  After sync_ms an fsync
 * of bytes durable here whose sending goes on is answered 0: they are not yet
 * on the server, and a failure after that is told by troubled.  After a
 * failure of the disk here that may have lost bytes, the answer is EIO until
 * the file is saved again from empty.
 */
void
rf_changes_sync(
	struct rf_changes *changes,
	struct rf_change *change,
	void (*done)(void *context, int error),
	void *context)
{
	struct change_waiter *waiter;
	struct change_waiter **last;
	int error;
	int answered;

	/* The place of the waiter is made before the lock is taken. */
	waiter = calloc(1, sizeof(*waiter));
	if (waiter == NULL) {
		done(context, EIO);
		return;
	}
	waiter->done = done;
	waiter->context = context;

	/* Decides what can be answered at once. */
	error = 0;
	answered = 1;
	(void)pthread_mutex_lock(&changes->lock);

	if (changes->halting != 0) {
		error = ECANCELED;
	} else if (change->unwanted != 0) {
		error = EIO;
	} else if (change->doubtful != 0) {
		/* The disk may have lost bytes, so nothing of them is ever called whole. */
		error = EIO;
	} else if (change->sent == 0) {
		answered = 0;
	}

	if (answered == 0) {
		change->asks++;
		waiter->deadline_ms = rf_change_now_ms() + changes->options.sync_ms;
		for (last = &change->waiters; *last != NULL; last = &(*last)->next)
			continue;
		*last = waiter;

		/* A blocked change is tried once more, and nothing waits for its time. */
		change->blocked = 0;
		change->unflushed = 0;
		change->interval_ms = 0;
		change->eio_tries = 0;
		change->due_ms = rf_change_now_ms();
		change->disk_due_ms = 0;
		if (change->since_ms == 0)
			change->since_ms = change->due_ms;
		(void)pthread_cond_broadcast(&changes->wake);
	}

	(void)pthread_mutex_unlock(&changes->lock);

	if (answered != 0) {
		free(waiter);
		done(context, error);
	}
}

/*
 * Tells what a node with a change looks like.
 */
int
rf_changes_shown(
	struct rf_changes *changes,
	uint64_t node,
	struct rf_info *info)
{
	struct rf_change *change;
	struct stat status;
	int looked;

	(void)pthread_mutex_lock(&changes->lock);

	/* A node without a change shows what the server told. */
	change = change_lookup(changes, node);
	looked = -1;
	if (change != NULL)
		looked = fstat(change->descriptor, &status);
	if (looked == 0) {
		memset(info, 0, sizeof(*info));
		info->kind = RF_KIND_FILE;
		info->known = RF_INFO_MODIFIED | RF_INFO_CHANGED;
		info->size = (uint64_t)status.st_size;

		/* A file being written has the backing's times; else those of the RELEASE. */
		info->modified = change->modified;
		info->changed = change->changed;
		if (change->modifiers > 0) {
			info->modified = status.st_mtim;
			info->changed = status.st_ctim;
		}
	}

	(void)pthread_mutex_unlock(&changes->lock);

	/* Reports whether info was filled. */
	if (looked != 0)
		return 0;
	return 1;
}

/*
 * Counts the changes the server does not have yet.
 */
void
rf_changes_count(
	struct rf_changes *changes,
	unsigned *waiting,
	unsigned *blocked)
{
	struct rf_change *change;
	unsigned open;
	unsigned stopped;

	(void)pthread_mutex_lock(&changes->lock);

	/* Those of an earlier run are not sent, and wait. */
	open = changes->left;
	stopped = 0;
	for (change = changes->list; change != NULL; change = change->next) {
		if (change->unwanted != 0 || change->sent != 0)
			continue;
		if (change->blocked != 0) {
			stopped++;
		} else {
			open++;
		}
	}

	(void)pthread_mutex_unlock(&changes->lock);

	*waiting = open;
	*blocked = stopped;
}

/*
 * Lists the changes the server does not have yet.
 */
int
rf_changes_list(
	struct rf_changes *changes,
	int (*each)(void *context, const struct rf_change_state *state),
	void *context)
{
	struct rf_change_state *states;
	struct rf_change *change;
	size_t count;
	size_t taken;
	size_t index;
	char *path;
	int result;

	states = NULL;
	taken = 0;
	result = 0;

	/* A copy of each is taken under the lock, and told without it. */
	(void)pthread_mutex_lock(&changes->lock);

	count = 0;
	for (change = changes->list; change != NULL; change = change->next)
		count++;
	if (count != 0) {
		states = calloc(count, sizeof(*states));
		if (states == NULL)
			result = ENOMEM;
	}
	for (change = changes->list; change != NULL && result == 0; change = change->next) {
		/* Not on the server: neither sent, nor thrown away, nor held back by a newer one. */
		if (change->unwanted != 0 || change->sent != 0 || change->held_by != NULL)
			continue;
		path = strdup(change->edit->path);
		if (path == NULL) {
			result = ENOMEM;
			break;
		}
		states[taken].node = change->node;
		states[taken].path = path;
		states[taken].error = change->blocked;
		states[taken].partial = change->partial;
		states[taken].doubtful = change->doubtful;
		taken++;
	}

	(void)pthread_mutex_unlock(&changes->lock);

	/* Each is told until one says to stop, and the copies are freed. */
	for (index = 0; index < taken; index++) {
		if (result == 0)
			result = each(context, &states[index]);
		free((void *)states[index].path);
	}
	free(states);

	/* Succeeded: every change was told, unless result says why not. */
	return result;
}

/* Reads the monotonic clock in milliseconds. */
int64_t
rf_change_now_ms(
	void)
{
	struct timespec now;

	/* The clock that never goes back. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: the time in milliseconds. */
	return (int64_t)now.tv_sec * 1000 + (int64_t)(now.tv_nsec / 1000000);
}

/* Makes a condition that waits on the monotonic clock. */
static int
change_make_wake(
	pthread_cond_t *wake)
{
	pthread_condattr_t attributes;
	int error;

	/* Chooses the clock that never jumps. */
	error = pthread_condattr_init(&attributes);
	if (error != 0)
		return error;
	error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	if (error == 0)
		error = pthread_cond_init(wake, &attributes);
	(void)pthread_condattr_destroy(&attributes);
	if (error != 0)
		return error;

	/* Succeeded: the condition is ready. */
	return 0;
}

/* Sleeps on the changes' condition until something changes or until_ms; the lock is held. */
void
rf_change_wait(
	struct rf_changes *changes,
	int64_t until_ms)
{
	struct timespec until;

	/* The absolute time on the monotonic clock. */
	until.tv_sec = (time_t)(until_ms / 1000);
	until.tv_nsec = (long)(until_ms % 1000) * 1000000L;
	(void)pthread_cond_timedwait(&changes->wake, &changes->lock, &until);
}

/* Tells whether the server said it takes no changes. */
static int
change_read_only(
	struct rf_changes *changes)
{
	struct rf_abilities abilities;
	int error;

	/* Before a first connection nothing is known, and the change is taken. */
	error = rf_server_abilities(changes->options.server, &abilities);
	if (error != 0)
		return 0;

	/* Succeeded: what the server said. */
	return abilities.read_only;
}

/* Tells whether a version of a file can be told from another one of the same size. */
static int
change_comparable(
	const struct rf_version *version)
{
	unsigned told;

	/* A time of the bytes, a time of the file or the server's own count. */
	told = version->known & (RF_INFO_MODIFIED | RF_INFO_CHANGED | RF_INFO_CHANGE);
	if (told == 0)
		return 0;

	/* Succeeded: a change by another can be seen. */
	return 1;
}

/* The errno a MODIFY or a truncating open answers for a failure of the disk. */
int
rf_change_modify_error(
	int error)
{
	/* The disk full, or a plain failure; a stop keeps its own word. */
	if (error == ENOSPC || error == EDQUOT)
		return ENOSPC;
	if (error == EROFS || error == ECANCELED || error == ETIMEDOUT || error == ESTALE)
		return error;

	/* Anything else is a failure of the disk. */
	return EIO;
}

/*
 * Tells whether a failure of the disk loses nothing and passes by itself: the
 * system keeps the unwritten bytes, and the same call is made again later.
 * Any other failure of a flush may have thrown bytes away.
 */
int
rf_change_passes(
	int error)
{
	if (error == ENOMEM || error == EINTR)
		return 1;
	if (error == EBUSY || error == EAGAIN)
		return 1;

	/* The failure stands. */
	return 0;
}

/* Makes a change in no list. */
static struct rf_change *
change_new(
	uint64_t node)
{
	struct rf_change *made;

	/* Allocates it, with no descriptor. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return NULL;
	made->node = node;
	made->descriptor = -1;
	made->due_ms = rf_change_now_ms();
	made->restore_size = CHANGE_UNKNOWN;

	/* Succeeded: the change is the caller's. */
	return made;
}

/* Frees a change; its edit stays. */
void
rf_change_free(
	struct rf_change *change)
{
	/* The descriptor, the hashes and the change. */
	if (change->descriptor >= 0)
		(void)close(change->descriptor);
	rf_marks_close(change->marks);
	free(change->units);
	free(change);
}

/* The change a node has: neither thrown away nor held back.  The lock is held. */
static struct rf_change *
change_lookup(
	struct rf_changes *changes,
	uint64_t node)
{
	struct rf_change *change;

	for (change = changes->list; change != NULL; change = change->next) {
		if (change->node == node && change->unwanted == 0 && change->held_by == NULL)
			return change;
	}

	/* The node has none. */
	return NULL;
}

/*
 * Whether another node has a change of the path.  A name whose kind changed
 * may get a new node while the change of the old one is there.  The lock is
 * held.
 */
static int
change_path_taken(
	struct rf_changes *changes,
	uint64_t node,
	const char *path)
{
	struct rf_change *change;
	int order;

	for (change = changes->list; change != NULL; change = change->next) {
		if (change->node == node || change->unwanted != 0 || change->held_by != NULL || change->ending != 0)
			continue;
		order = strcmp(change->edit->path, path);
		if (order == 0)
			return 1;
	}

	/* No other node has one. */
	return 0;
}

/*
 * Whether an earlier run left a change of the path that it was sending: whether
 * the server kept what it took is not known, so the path's changes send all.
 * The changes an earlier run left stay as they are while this one runs.
 */
static int
change_left_sending(
	struct rf_changes *changes,
	const char *path)
{
	struct rf_edit *left;
	int order;

	for (left = rf_edits_left(changes->options.edits); left != NULL; left = left->next) {
		if (left->sending == 0)
			continue;
		order = strcmp(left->path, path);
		if (order == 0)
			return 1;
	}

	/* None was. */
	return 0;
}

/* Puts a change at the head of the list; the lock is held. */
static void
change_link(
	struct rf_changes *changes,
	struct rf_change *change)
{
	change->next = changes->list;
	changes->list = change;
}

/* Takes a change out of the list and out of its chain; the lock is held. */
void
rf_change_unlink(
	struct rf_changes *changes,
	struct rf_change *change)
{
	struct rf_change **link;

	/* Closes the chain over it; what was taken over from it is given back to no other. */
	if (change->held_by != NULL) {
		change->held_by->over = change->over;
		change->held_by->borrowed = 0;
		change->held_by->owed = 0;
	}
	if (change->over != NULL)
		change->over->held_by = change->held_by;
	change->held_by = NULL;
	change->over = NULL;

	/* Out of the list. */
	for (link = &changes->list; *link != NULL; link = &(*link)->next) {
		if (*link == change) {
			*link = change->next;
			return;
		}
	}
}

/*
 * Waits for a change a sender has and takes it, having its call of the server
 * given up, unless it is a close, so that it lets go soon.  The lock is held.  The caller checked that the
 * change is not ending, and a wanted change does not start to.
 */
static int
change_take(
	struct rf_changes *changes,
	struct rf_change *change,
	int64_t timeout_ms)
{
	int64_t until_ms;

	until_ms = rf_change_now_ms() + timeout_ms;
	change->wanted++;
	change_give_up_call(changes, change);
	(void)pthread_cond_broadcast(&changes->wake);

	/* Sleeps while somebody else has it. */
	while (change->busy != 0) {
		if (rf_change_now_ms() >= until_ms) {
			change->wanted--;
			return ETIMEDOUT;
		}
		rf_change_wait(changes, until_ms);
	}
	change->wanted--;
	change->busy = 1;

	/* Succeeded: the change is the caller's until rf_change_give_back. */
	return 0;
}

/* Lets go of a change taken by change_take or a sender; the lock is held. */
void
rf_change_give_back(
	struct rf_changes *changes,
	struct rf_change *change)
{
	change->busy = 0;
	(void)pthread_cond_broadcast(&changes->wake);
}

/* Makes the call a sender is in end soon, but not a close; the lock is held. */
static void
change_give_up_call(
	struct rf_changes *changes,
	struct rf_change *change)
{
	if (change->turn != NULL && change->closing == 0)
		rf_server_give_up(changes->options.server, change->turn);
}

/* Moves one waiter to a list of answers; the caller took it off its change. */
void
rf_change_answer(
	struct change_waiter *waiter,
	int error,
	struct change_waiter **answers)
{
	waiter->error = error;
	waiter->next = *answers;
	*answers = waiter;
}

/* Moves every waiter of a change to a list of answers; the lock is held. */
void
rf_change_answer_all(
	struct rf_change *change,
	int error,
	struct change_waiter **answers)
{
	struct change_waiter *waiter;

	while (change->waiters != NULL) {
		waiter = change->waiters;
		change->waiters = waiter->next;
		rf_change_answer(waiter, error, answers);
	}
}

/* Tells each waiter of a list its answer, with no lock held. */
void
rf_change_deliver(
	struct change_waiter *answers)
{
	struct change_waiter *next;

	for (; answers != NULL; answers = next) {
		next = answers->next;
		answers->done(answers->context, answers->error);
		free(answers);
	}
}

/* Notes that a changed content was released: what is there is to be sent.  The lock is held. */
static void
change_release(
	struct rf_change *change)
{
	int64_t now_ms;

	now_ms = rf_change_now_ms();
	change->epoch++;
	change->sent = 0;

	/* A blocked or waiting change is tried again at once; a disk that lost bytes keeps it stopped. */
	if (change->doubtful != 0)
		change->blocked = EIO;
	else
		change->blocked = 0;
	change->unflushed = 0;
	change->interval_ms = 0;
	change->eio_tries = 0;
	change->due_ms = now_ms;
	change->disk_due_ms = 0;
	if (change->since_ms == 0)
		change->since_ms = now_ms;
}

/*
 * Throws away a truncating open nobody used: the change it held, if any, is
 * the node's again.  The lock is held.
 */
static void
change_discard(
	struct rf_changes *changes,
	struct rf_change *change,
	struct change_waiter **answers)
{
	struct rf_change *older;
	struct rf_change *newer;
	int same;

	older = change->over;
	newer = change->held_by;
	change->unwanted = 1;
	change->due_ms = rf_change_now_ms();

	/*
	 * It may have taken over the older one's handle, and by closing it the
	 * version of the older one's writing, without changing the server's file
	 * itself.  That version goes back to the older one, while the older one
	 * still knows what it knew when the handle was taken; a handle not yet
	 * closed goes back too.  While a sender has either of them nothing is
	 * given back, and the older one finds the server's file not the one it
	 * knows.
	 */
	same = 0;
	if (older != NULL && change->busy == 0 && older->busy == 0 && (change->owed != 0 || change->borrowed != 0))
		same = rf_version_same(&older->edit->seen, &change->older_seen);
	if (same != 0 && change->owed != 0)
		older->edit->seen = change->owed_seen;
	if (same != 0 && older->file == NULL && change->file != NULL && change->borrowed != 0 && change->written != 0) {
		older->file = change->file;
		older->generation = change->generation;
		older->written = change->written;
		older->size_low = change->size_low;
		older->size_high = change->size_high;
		older->leaving = 1;
		older->trusted = 0;
		older->leave_due_ms = 0;
		change->file = NULL;
		change->leaving = 0;
		change->borrowed = 0;
	}

	/* Closes the chain over it. */
	if (older != NULL)
		older->held_by = newer;
	if (newer != NULL) {
		newer->over = older;

		/* What it took over was this one's, which is gone: it gives nothing back. */
		newer->borrowed = 0;
		newer->owed = 0;
	}
	change->over = NULL;
	change->held_by = NULL;

	/* A close of the handle it took over may have failed: the older one sends all again too. */
	if (older != NULL && change->resend != 0)
		older->resend = 1;

	/*
	 * The older one goes on, with its own fsyncs.  Those of the thrown one
	 * waited for bytes that nobody keeps: they are not answered 0.
	 */
	if (older != NULL && newer == NULL)
		older->due_ms = change->due_ms;
	rf_change_answer_all(change, EIO, answers);
	(void)pthread_cond_broadcast(&changes->wake);
}

/* Moves the fsyncs of one change to another; their bytes are not known to be durable there.  The lock is held. */
void
rf_change_move_waiters(
	struct rf_change *from,
	struct rf_change *to)
{
	struct change_waiter **last;
	struct change_waiter *waiter;

	for (waiter = from->waiters; waiter != NULL; waiter = waiter->next) {
		waiter->durable = 0;
		waiter->sync_marked = 0;
	}
	for (last = &to->waiters; *last != NULL; last = &(*last)->next)
		continue;
	*last = from->waiters;
	from->waiters = NULL;
}

/* Saves the record as OPEN before more is written; the caller has the change. */
static int
change_record_open(
	struct rf_changes *changes,
	struct rf_change *change)
{
	enum rf_edit_phase before;
	int error;

	before = change->edit->phase;
	change->edit->phase = RF_EDIT_OPEN;
	error = rf_edits_save(changes->options.edits, change->edit);
	if (error != 0) {
		change->edit->phase = before;
		return error;
	}

	(void)pthread_mutex_lock(&changes->lock);

	change->record_unsure = 0;

	(void)pthread_mutex_unlock(&changes->lock);

	/* Succeeded: the record on the disk says that programs may change the bytes. */
	return 0;
}

/* Times out the fsyncs, and answers those of a change that has no connection. */
static void *
change_watch_main(
	void *argument)
{
	struct rf_changes *changes;
	struct rf_change *change;
	struct change_waiter *answers;
	struct change_waiter **link;
	struct change_waiter *waiter;
	int64_t now_ms;
	int64_t wake_ms;
	int64_t poll_ms;
	int connected;
	int error;

	changes = argument;
	poll_ms = CHANGE_POLL_MS;
	if (changes->options.retry_ms < poll_ms)
		poll_ms = changes->options.retry_ms;

	for (;;) {
		connected = rf_server_phase(changes->options.server) == RF_PHASE_CONNECTED;
		answers = NULL;

		(void)pthread_mutex_lock(&changes->lock);

		if (changes->halting != 0) {
			(void)pthread_mutex_unlock(&changes->lock);
			break;
		}
		now_ms = rf_change_now_ms();
		wake_ms = now_ms + poll_ms;
		for (change = changes->list; change != NULL; change = change->next) {
			for (link = &change->waiters; *link != NULL;) {
				waiter = *link;
				error = 0;
				if (connected != 0)
					waiter->offline_ms = 0;
				else if (waiter->offline_ms == 0)
					waiter->offline_ms = now_ms;

				/* At the end of the wait a sending that goes on, of bytes on this disk, is a success. */
				if (now_ms >= waiter->deadline_ms) {
					error = ETIMEDOUT;
					if (waiter->durable != 0 && change->moved_ms != 0 &&
					    now_ms - change->moved_ms < changes->options.still_ms)
						error = 0;
				} else if (waiter->offline_ms != 0 && now_ms - waiter->offline_ms >= changes->options.retry_ms) {
					error = ENETUNREACH;
				} else {
					if (waiter->deadline_ms < wake_ms)
						wake_ms = waiter->deadline_ms;
					link = &waiter->next;
					continue;
				}
				*link = waiter->next;
				rf_change_answer(waiter, error, &answers);
			}
		}

		/* With no change there is nothing to time out: sleeps until one is made. */
		if (answers == NULL && changes->list == NULL)
			(void)pthread_cond_wait(&changes->wake, &changes->lock);
		else if (answers == NULL)
			rf_change_wait(changes, wake_ms);

		(void)pthread_mutex_unlock(&changes->lock);

		rf_change_deliver(answers);
	}

	return NULL;
}

/*
 * Makes durable what was released, on the disk only; with put_away, also ends
 * what nobody uses and the server has or nobody wants.
 */
static void
change_settle(
	struct rf_changes *changes,
	int put_away)
{
	struct rf_change *change;
	struct change_waiter *answers;
	int end;
	int freed;

	(void)pthread_mutex_lock(&changes->lock);

	for (change = changes->list; change != NULL; change = change->next)
		change->settled = 0;

	for (;;) {
		/* One at a time, from the head again, as the list may change meanwhile. */
		for (change = changes->list; change != NULL; change = change->next) {
			if (change->settled == 0)
				break;
		}
		if (change == NULL)
			break;
		change->settled = 1;
		while (change->busy != 0)
			rf_change_wait(changes, rf_change_now_ms() + CHANGE_POLL_MS);
		change->busy = 1;
		end = put_away != 0 && change->users == 0 && change->wanted == 0 &&
		      (change->unwanted != 0 || change->sent != 0);
		if (end != 0)
			change->ending = 1;

		(void)pthread_mutex_unlock(&changes->lock);

		answers = NULL;
		freed = 0;
		if (end != 0)
			freed = rf_change_put_away(changes, change, &answers);
		else
			(void)rf_change_disk(changes, change, &answers);

		(void)pthread_mutex_lock(&changes->lock);

		if (freed == 0)
			rf_change_give_back(changes, change);

		(void)pthread_mutex_unlock(&changes->lock);

		rf_change_deliver(answers);

		(void)pthread_mutex_lock(&changes->lock);
	}

	(void)pthread_mutex_unlock(&changes->lock);
}

/* Joins the threads, once; the halt is set. */
static void
change_join_threads(
	struct rf_changes *changes)
{
	unsigned index;

	if (changes->joined != 0)
		return;
	changes->joined = 1;

	for (index = 0; index < changes->started; index++)
		(void)pthread_join(changes->senders[index].thread, NULL);
	if (changes->watching != 0)
		(void)pthread_join(changes->watcher, NULL);
}

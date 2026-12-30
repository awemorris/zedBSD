/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sending of the changed files (change.h).
 *
 * A change holds one rf_edit: the bytes and the record on the disk.  Sender
 * threads take one change at a time, make what was released durable
 * (CLOSED), compare the server's file with the version the change began
 * from, and write the units of 64 KiB whose hash differs from what the
 * server is known to have.  The hashes are taken at MODIFY from the bytes of
 * the version, are kept in memory only, and are thrown away whenever it
 * cannot be told what the server holds, so that everything is sent again.
 * A change ends only when the server has it, and a record says so before the
 * bytes leave the directory; every failure leaves the bytes and the record,
 * and the change waits to be tried again or stays blocked.
 *
 * The server's file is written only while it is the version the change knows
 * (seen).  That version moves on only by the change's own writing: by what a
 * close of the handle that was written tells, or by a look at the name that
 * agrees with it.  A handle is kept from one round to the next only after a
 * flush that was followed by such a look, and the name is looked at again
 * before the handle is used; a round that stops for any reason closes it.  A
 * size or a version that cannot be the change's own blocks the change, and so
 * does a handle lost before it told what it held.
 *
 * One lock, changes->lock, guards the list of the changes and their flags; it
 * is the last lock taken, and nothing of the disk, the backend or a callback
 * is called with it held (but fstat, which reads the inode in memory).  The
 * record, the hashes and the server's file of a change belong to the thread
 * that set its busy flag.  A change is freed only by the thread that set
 * ending, when no content uses it and nobody waits for it.
 */

#include "userland/desktop/remotefiles/change.h"
#include "userland/base/libcrypto/cryc-sha2.h"

#include <sys/stat.h>

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The most units a change keeps hashes of, 16 GiB of them; a unit past them is always sent. */
#define CHANGE_UNITS_MOST	(UINT64_C(16) * 1024U * 1024U * 1024U / RF_UNIT)

/* The units one write sends at the most: 1 MiB. */
#define CHANGE_BATCH		16U

/* The bytes of a unit's hash that are kept. */
#define CHANGE_HASH_SIZE	16U

/* How many times a change is tried again after EIO before it is blocked. */
#define CHANGE_EIO_MOST		3U

/* The longest wait between tries, in retry_ms: after what passes, and after EBUSY, whose first is five. */
#define CHANGE_BACKOFF_MOST	30
#define CHANGE_HELD_FIRST	5
#define CHANGE_HELD_MOST	300

/* How long a MODIFY or a truncating open waits for a change a sender has. */
#define CHANGE_TAKE_MS		10000

/* How often a sleeping sender or watcher looks at the connection at the least. */
#define CHANGE_POLL_MS		1000

/* How long a change waits for a connection that is being checked. */
#define CHANGE_STANDING_MS	100

/* What the server holds when it cannot be told. */
#define CHANGE_UNKNOWN		UINT64_MAX

/* A round stopped without a failure: to be taken up again at once, or after a little while. */
#define CHANGE_YIELD		(-1)
#define CHANGE_LATER		(-2)

/* A record could not be saved for want of room on this disk; the server's being full is ENOSPC. */
#define CHANGE_DISK_FULL	(-3)

/* What the server is known to have of one unit: length bytes of this hash; a length of 0 is not known. */
struct change_unit {
	uint32_t length;
	uint8_t hash[CHANGE_HASH_SIZE];
};

/*
 * One fsync that waits.  It lives on its change until it is answered, is
 * moved to an answer list under the lock, and is freed after done was called.
 */
struct change_waiter {
	struct change_waiter *next;
	void (*done)(void *context, int error);
	void *context;
	int error;			/* what done is told */
	int64_t deadline_ms;
	int64_t offline_ms;		/* when the connection was first seen gone; 0: not since */
	int durable;			/* the bytes were made durable after it came */
	int sync_marked;		/* it was there when the running flush of the bytes began */
	int lost;			/* one loss of the connection was waited out */
};

/*
 * One changed file, from the MODIFY until the server has it.  Newer is
 * held_by: a truncating open made it, and this one is not sent while it
 * lives.  over is the older one this one holds.  A change with a node and
 * neither unwanted nor held_by is the node's; there is at most one.
 */
struct rf_change {
	struct rf_change *next;		/* every change of the mount, the newest first */
	struct rf_change *held_by;
	struct rf_change *over;
	uint64_t node;
	struct rf_edit *edit;
	int descriptor;			/* the sender's own on the bytes */
	struct change_waiter *waiters;
	unsigned users;			/* the contents that use it */
	unsigned modifiers;		/* those of them that were answered to MODIFY and did not release */
	uint64_t epoch;			/* one more at each release of a changed content */
	uint64_t closed_epoch;		/* the epoch whose bytes are durable with the record CLOSED */
	int empty;			/* it began with a truncating open */
	int unwanted;			/* nobody wants it: only to be put away */
	int sent;			/* the server has all of it */
	int blocked;			/* the errno that stops the sending; 0: none */
	int unflushed;			/* the bytes or the record could not be made durable */
	int latched;			/* a failed flush of the bytes that no fsync was told yet */
	int record_unsure;		/* the record on the disk may say SENT */
	int busy;			/* a thread has the record, the hashes and the server's file */
	int ending;			/* the busy thread frees it */
	unsigned wanted;		/* threads that wait for it */
	struct rf_turn *turn;		/* the backend call under way; NULL: none */
	int writing;			/* that call is a write */
	struct timespec modified;	/* the times of the last RELEASE */
	struct timespec changed;
	int64_t since_ms;		/* when it began to wait to be sent */
	int64_t due_ms;			/* not tried before */
	int64_t disk_due_ms;		/* nothing of it, the disk's part either, before this; 0: at once */
	int64_t interval_ms;		/* the wait after the last failure; 0: none failed */
	unsigned eio_tries;
	int offline;			/* a sender saw it without a connection */
	int64_t moved_ms;		/* when a call of the backend last went well */
	struct rf_file *file;		/* open on the server for writing; NULL: none */
	uint64_t generation;		/* of the connection file is open on */
	int written;			/* file was written or cut since seen was taken from the server */
	int known;			/* the hashes hold although sending is set: the handle was closed and told its version */
	int timed;			/* a time was asked for and not yet seen to be taken */
	struct timespec timed_at;	/* that time */
	uint64_t server_size;		/* the size of the server's file; CHANGE_UNKNOWN */
	struct change_unit *units;
	uint64_t unit_count;
	uint64_t asks;			/* one more at each fsync that has to wait */
	uint64_t cursor;		/* the units before it the server has, as of cursor_epoch and cursor_asks */
	uint64_t cursor_epoch;
	uint64_t cursor_asks;
	int settled;			/* rf_changes_halt or close has seen it */
};

/* One sender thread, its buffer and the fsyncs it answers once it let go of the change. */
struct change_sender {
	struct rf_changes *changes;
	pthread_t thread;
	uint8_t *buffer;		/* CHANGE_BATCH units */
	struct change_waiter *answers;
};

/*
 * The changes of one mount.  lock guards list, idle, halting and the flags of
 * the changes; wake is broadcast when any of them changes.
 */
struct rf_changes {
	struct rf_changes_options options;
	pthread_mutex_t lock;
	pthread_cond_t wake;
	struct rf_change *list;
	struct change_sender *senders;
	unsigned started;		/* senders running */
	unsigned idle;			/* senders sleeping */
	pthread_t watcher;		/* times out the fsyncs */
	int watching;
	int halting;			/* set once, by rf_changes_halt */
	int joined;			/* the threads were joined */
	unsigned left;			/* changes an earlier run left */
};

static int64_t change_now_ms(void);
static int change_make_wake(pthread_cond_t *wake);
static void change_wait(struct rf_changes *changes, int64_t until_ms);
static int change_read_only(struct rf_changes *changes);
static unsigned change_can(struct rf_changes *changes);
static int change_modify_error(int error);
static struct rf_change *change_new(uint64_t node);
static void change_free(struct rf_change *change);
static struct rf_change *change_lookup(struct rf_changes *changes, uint64_t node);
static void change_link(struct rf_changes *changes, struct rf_change *change);
static void change_unlink(struct rf_changes *changes, struct rf_change *change);
static int change_take(struct rf_changes *changes, struct rf_change *change, int64_t timeout_ms);
static void change_give_back(struct rf_changes *changes, struct rf_change *change);
static void change_give_up_write(struct rf_changes *changes, struct rf_change *change);
static void change_answer(struct change_waiter *waiter, int error, struct change_waiter **answers);
static void change_answer_all(struct rf_change *change, int error, struct change_waiter **answers);
static void change_deliver(struct change_waiter *answers);
static void change_release(struct rf_change *change);
static void change_back_off(struct rf_change *change, int64_t first_ms, int64_t most_ms);
static int change_wants_send(const struct rf_change *change);
static void change_discard(struct rf_changes *changes, struct rf_change *change, struct change_waiter **answers);
static void change_drop_over(struct rf_change *change);
static void change_move_waiters(struct rf_change *from, struct rf_change *to);
static int change_record_open(struct rf_changes *changes, struct rf_change *change);
static uint64_t change_units_of(uint64_t size);
static void change_hash(const uint8_t *bytes, size_t size, uint8_t *out);
static int change_pread(int descriptor, uint8_t *bytes, size_t size, uint64_t offset, size_t *got);
static void change_hash_base(struct rf_changes *changes, struct rf_change *change);
static void change_fit(struct rf_change *change, uint64_t size);
static void change_forget(struct rf_change *change);
static void change_forget_beyond(struct rf_change *change, uint64_t size);
static void *change_sender_main(void *argument);
static struct rf_change *change_pick(struct rf_changes *changes, int connected, int64_t now_ms, int64_t *wake_ms, int *put_away);
static int change_more_urgent(struct rf_changes *changes, struct rf_change *change);
static int change_run(struct change_sender *sender, struct rf_change *change, int put_away, int connected);
static int change_disk(struct rf_changes *changes, struct rf_change *change, struct change_waiter **answers);
static int change_send(struct change_sender *sender, struct rf_change *change);
static int change_enter(struct rf_changes *changes, struct rf_change *change, struct rf_turn *turn, int writing);
static void change_leave_call(struct rf_changes *changes, struct rf_change *change, struct rf_turn *turn, int error);
static int change_open(struct rf_changes *changes, struct rf_change *change);
static int change_units(struct change_sender *sender, struct rf_change *change, uint64_t size);
static int change_write(struct change_sender *sender, struct rf_change *change, uint64_t first, unsigned count, const struct change_unit *batch);
static int change_resize(struct rf_changes *changes, struct rf_change *change, uint64_t size);
static int change_mark_sending(struct rf_changes *changes, struct rf_change *change);
static int change_finish(struct rf_changes *changes, struct rf_change *change, uint64_t size, uint64_t epoch, struct rf_info *info, int *closed);
static int change_look(struct rf_changes *changes, struct rf_change *change, struct rf_info *info);
static int change_same(struct rf_changes *changes, const struct rf_change *change, const struct rf_version *now);
static int change_checked(struct rf_changes *changes, const struct rf_change *change, const struct rf_info *info, uint64_t size);
static void change_take_close(struct rf_changes *changes, struct rf_change *change, const struct rf_info *info);
static int change_save(struct rf_changes *changes, struct rf_change *change);
static int change_done(struct change_sender *sender, struct rf_change *change, uint64_t epoch, const struct rf_info *info, int closed);
static int change_failed(struct change_sender *sender, struct rf_change *change, uint64_t epoch, int error);
static void change_drop_file(struct rf_changes *changes, struct rf_change *change, int keep);
static int change_put_away(struct rf_changes *changes, struct rf_change *change, struct change_waiter **answers);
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
		error = pthread_create(&made->senders[index].thread, NULL, change_sender_main, &made->senders[index]);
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
		change_answer_all(change, ECANCELED, &answers);
	}
	(void)pthread_cond_broadcast(&changes->wake);

	(void)pthread_mutex_unlock(&changes->lock);

	change_deliver(answers);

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
		change_free(change);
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
	int error;

	/* A server that takes no changes refuses at once. */
	read_only = change_read_only(changes);
	if (read_only != 0)
		return EROFS;

	/* The change is made before anything moves. */
	made = change_new(node);
	if (made == NULL)
		return EIO;

	/* One change of a node at a time: the kernel keeps one content of a node. */
	(void)pthread_mutex_lock(&changes->lock);

	halting = changes->halting;
	there = change_lookup(changes, node);

	(void)pthread_mutex_unlock(&changes->lock);

	if (halting != 0 || there != NULL) {
		change_free(made);
		if (halting != 0)
			return ECANCELED;
		return EIO;
	}

	/* The record, then the bytes leave the cache. */
	error = rf_edits_take(changes->options.edits, copy, &made->edit);
	if (error != 0) {
		change_free(made);
		error = change_modify_error(error);
		return error;
	}

	/* The sender's own descriptor; without one the change cannot be sent. */
	error = rf_edits_descriptor(changes->options.edits, made->edit, &made->descriptor);
	if (error != 0) {
		(void)rf_edits_end(changes->options.edits, made->edit, &made->edit->seen);
		made->edit = NULL;
		change_free(made);
		error = change_modify_error(error);
		return error;
	}

	/* The server's file is the version of the copy, and its units are those hashes. */
	made->server_size = made->edit->seen.size;
	made->modified = made->edit->modified;
	made->changed = made->edit->changed;
	change_hash_base(changes, made);
	made->users = 1U;
	made->modifiers = 1U;

	/* Joins the list. */
	(void)pthread_mutex_lock(&changes->lock);

	change_link(changes, made);
	(void)pthread_cond_broadcast(&changes->wake);

	(void)pthread_mutex_unlock(&changes->lock);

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
	struct rf_version version;
	int opened;
	int read_only;
	int error;

	/* A server that takes no changes refuses at once. */
	read_only = change_read_only(changes);
	if (read_only != 0)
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
		before = change_lookup(changes, node);
		if (before == NULL)
			break;

		/* One that is being put away is waited for and looked up again. */
		if (before->ending != 0) {
			change_wait(changes, change_now_ms() + CHANGE_POLL_MS);
			continue;
		}
		error = change_take(changes, before, CHANGE_TAKE_MS);
		if (error != 0)
			break;

		/* It may have been discarded or held by another meanwhile. */
		if (before->unwanted == 0 && before->held_by == NULL)
			break;
		change_give_back(changes, before);
		before = NULL;
	}

	(void)pthread_mutex_unlock(&changes->lock);

	if (error != 0) {
		change_free(made);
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
		change_free(made);
		if (before != NULL) {
			(void)pthread_mutex_lock(&changes->lock);

			change_give_back(changes, before);

			(void)pthread_mutex_unlock(&changes->lock);
		}
		error = change_modify_error(error);
		return error;
	}

	/* A truncation is a change at this time, and an open with O_TRUNC counts as a MODIFY. */
	made->server_size = version.size;
	made->modified = made->edit->modified;
	made->changed = made->edit->changed;
	made->users = 1U;
	made->modifiers = 1U;

	/* The new one holds the older one, and accepts the time the older one asked for. */
	(void)pthread_mutex_lock(&changes->lock);

	if (before != NULL) {
		made->over = before;
		before->held_by = made;
		made->timed = before->timed;
		made->timed_at = before->timed_at;
		change_give_back(changes, before);
	}
	change_link(changes, made);
	(void)pthread_cond_broadcast(&changes->wake);

	(void)pthread_mutex_unlock(&changes->lock);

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
		change_wait(changes, change_now_ms() + CHANGE_POLL_MS);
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

			change_give_back(changes, there);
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
		error = change_modify_error(error);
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
		change_give_back(changes, change);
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
	}
	change_give_back(changes, change);

	(void)pthread_mutex_unlock(&changes->lock);

	if (error != 0) {
		error = change_modify_error(error);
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
		   change->epoch == 0 && change->unwanted == 0) {
		/* A truncating open nobody used: the old contents stand. */
		change_discard(changes, change, &answers);
	}

	/* With nobody left that could write, what was answered to MODIFY is released. */
	if (change->users == 0 && change->modifiers > 0 && change->unwanted == 0) {
		change->modifiers = 0;
		change_release(change);
	}
	(void)pthread_cond_broadcast(&changes->wake);

	(void)pthread_mutex_unlock(&changes->lock);

	change_deliver(answers);
}

/*
 * Waits, through done, until the server has a change.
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
	} else if (change->latched != 0) {
		/* A flush of the bytes that failed is told once, and tried again. */
		error = change->latched;
		change->latched = 0;
		change->blocked = 0;
		change->unflushed = 0;
		change->due_ms = change_now_ms();
		(void)pthread_cond_broadcast(&changes->wake);
	} else if (change->sent == 0) {
		answered = 0;
	}

	if (answered == 0) {
		change->asks++;
		waiter->deadline_ms = change_now_ms() + changes->options.sync_ms;
		for (last = &change->waiters; *last != NULL; last = &(*last)->next)
			continue;
		*last = waiter;

		/* A blocked change is tried once more, and nothing waits for its time. */
		change->blocked = 0;
		change->unflushed = 0;
		change->interval_ms = 0;
		change->eio_tries = 0;
		change->due_ms = change_now_ms();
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

/* Reads the monotonic clock in milliseconds. */
static int64_t
change_now_ms(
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
static void
change_wait(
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

/* The errno a MODIFY or a truncating open answers for a failure of the disk. */
static int
change_modify_error(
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
	made->due_ms = change_now_ms();

	/* Succeeded: the change is the caller's. */
	return made;
}

/* Frees a change; its edit stays. */
static void
change_free(
	struct rf_change *change)
{
	/* The descriptor, the hashes and the change. */
	if (change->descriptor >= 0)
		(void)close(change->descriptor);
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
static void
change_unlink(
	struct rf_changes *changes,
	struct rf_change *change)
{
	struct rf_change **link;

	/* Closes the chain over it. */
	if (change->held_by != NULL)
		change->held_by->over = change->over;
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
 * Waits for a change a sender has and takes it, having its write given up so
 * that it lets go soon.  The lock is held.  The caller checked that the
 * change is not ending, and a wanted change does not start to.
 */
static int
change_take(
	struct rf_changes *changes,
	struct rf_change *change,
	int64_t timeout_ms)
{
	int64_t until_ms;

	until_ms = change_now_ms() + timeout_ms;
	change->wanted++;
	change_give_up_write(changes, change);
	(void)pthread_cond_broadcast(&changes->wake);

	/* Sleeps while somebody else has it. */
	while (change->busy != 0) {
		if (change_now_ms() >= until_ms) {
			change->wanted--;
			return ETIMEDOUT;
		}
		change_wait(changes, until_ms);
	}
	change->wanted--;
	change->busy = 1;

	/* Succeeded: the change is the caller's until change_give_back. */
	return 0;
}

/* Lets go of a change taken by change_take or a sender; the lock is held. */
static void
change_give_back(
	struct rf_changes *changes,
	struct rf_change *change)
{
	change->busy = 0;
	(void)pthread_cond_broadcast(&changes->wake);
}

/* Makes the write a sender is in end soon; the lock is held. */
static void
change_give_up_write(
	struct rf_changes *changes,
	struct rf_change *change)
{
	if (change->turn != NULL && change->writing != 0)
		rf_server_give_up(changes->options.server, change->turn);
}

/* Moves one waiter to a list of answers; the caller took it off its change. */
static void
change_answer(
	struct change_waiter *waiter,
	int error,
	struct change_waiter **answers)
{
	waiter->error = error;
	waiter->next = *answers;
	*answers = waiter;
}

/* Moves every waiter of a change to a list of answers; the lock is held. */
static void
change_answer_all(
	struct rf_change *change,
	int error,
	struct change_waiter **answers)
{
	struct change_waiter *waiter;

	while (change->waiters != NULL) {
		waiter = change->waiters;
		change->waiters = waiter->next;
		change_answer(waiter, error, answers);
	}
}

/* Tells each waiter of a list its answer, with no lock held. */
static void
change_deliver(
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

	now_ms = change_now_ms();
	change->epoch++;
	change->sent = 0;

	/* A blocked or waiting change is tried again at once. */
	change->blocked = 0;
	change->unflushed = 0;
	change->interval_ms = 0;
	change->eio_tries = 0;
	change->due_ms = now_ms;
	change->disk_due_ms = 0;
	if (change->since_ms == 0)
		change->since_ms = now_ms;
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
	change->due_ms = change_now_ms() + change->interval_ms;
}

/* Tells whether a change has something the server is to get now; the lock is held. */
static int
change_wants_send(
	const struct rf_change *change)
{
	if (change->held_by != NULL || change->unwanted != 0 || change->sent != 0 || change->blocked != 0)
		return 0;

	/* An fsync's bytes, or a release's. */
	return change->waiters != NULL || (change->modifiers == 0 && change->epoch != 0);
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

	older = change->over;
	newer = change->held_by;
	change->unwanted = 1;
	change->due_ms = change_now_ms();

	/* Closes the chain over it. */
	if (older != NULL)
		older->held_by = newer;
	if (newer != NULL)
		newer->over = older;
	change->over = NULL;
	change->held_by = NULL;

	/* The older one goes on; its fsyncs stay. */
	if (older != NULL) {
		if (newer == NULL)
			older->due_ms = change->due_ms;
		change_move_waiters(change, older);
	} else {
		change_answer_all(change, 0, answers);
	}
	(void)pthread_cond_broadcast(&changes->wake);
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
		older->due_ms = change_now_ms();
		change_move_waiters(older, change);
	}
	change->over = NULL;
}

/* Moves the fsyncs of one change to another; their bytes are not known to be durable there.  The lock is held. */
static void
change_move_waiters(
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

/* The units of a file of size bytes. */
static uint64_t
change_units_of(
	uint64_t size)
{
	return size / RF_UNIT + (size % RF_UNIT != 0);
}

/* The first CHANGE_HASH_SIZE bytes of the SHA-256 of a unit. */
static void
change_hash(
	const uint8_t *bytes,
	size_t size,
	uint8_t *out)
{
	struct cryc_sha256 hash;
	uint8_t digest[CRYC_SHA256_SIZE];

	cryc_sha256_init(&hash);
	cryc_sha256_update(&hash, bytes, size);
	cryc_sha256_final(&hash, digest);
	memcpy(out, digest, CHANGE_HASH_SIZE);
}

/* Reads up to size bytes at offset; *got is less than size only at the end of the file. */
static int
change_pread(
	int descriptor,
	uint8_t *bytes,
	size_t size,
	uint64_t offset,
	size_t *got)
{
	size_t done;
	ssize_t read_here;

	for (done = 0; done < size; done += (size_t)read_here) {
		read_here = pread(descriptor, bytes + done, size - done, (off_t)(offset + done));
		if (read_here < 0 && errno == EINTR) {
			read_here = 0;
			continue;
		}
		if (read_here < 0)
			return errno;
		if (read_here == 0)
			break;
	}
	*got = done;

	/* Succeeded: *got says how much there was. */
	return 0;
}

/*
 * Takes the hashes of the bytes of a change that is only now about to be
 * written, which are those of the server's file.  A unit not reached in
 * hash_ms, or that cannot be read, is not known and is sent.
 */
static void
change_hash_base(
	struct rf_changes *changes,
	struct rf_change *change)
{
	uint8_t *buffer;
	uint64_t size;
	uint64_t count;
	uint64_t unit;
	size_t length;
	size_t got;
	int64_t until_ms;
	int error;

	size = change->edit->seen.size;
	count = change_units_of(size);
	if (count > CHANGE_UNITS_MOST)
		count = CHANGE_UNITS_MOST;
	if (count == 0)
		return;

	/* Without room for the table every unit is sent. */
	change->units = calloc((size_t)count, sizeof(*change->units));
	buffer = malloc(RF_UNIT);
	if (change->units == NULL || buffer == NULL) {
		free(change->units);
		free(buffer);
		change->units = NULL;
		return;
	}
	change->unit_count = count;

	/* One unit at a time, until the time is up. */
	until_ms = change_now_ms() + changes->options.hash_ms;
	for (unit = 0; unit < count; unit++) {
		if (change_now_ms() >= until_ms)
			break;
		length = RF_UNIT;
		if (size - unit * RF_UNIT < RF_UNIT)
			length = (size_t)(size - unit * RF_UNIT);
		error = change_pread(change->descriptor, buffer, length, unit * RF_UNIT, &got);
		if (error != 0 || got != length)
			break;
		change_hash(buffer, got, change->units[unit].hash);
		change->units[unit].length = (uint32_t)got;
	}
	free(buffer);
}

/* Makes the table reach the units of a file of size bytes, when there is room. */
static void
change_fit(
	struct rf_change *change,
	uint64_t size)
{
	struct change_unit *grown;
	uint64_t count;

	count = change_units_of(size);
	if (count > CHANGE_UNITS_MOST)
		count = CHANGE_UNITS_MOST;
	if (count <= change->unit_count)
		return;

	/* The new units are not known. */
	grown = realloc(change->units, (size_t)count * sizeof(*grown));
	if (grown == NULL)
		return;
	memset(grown + change->unit_count, 0, (size_t)(count - change->unit_count) * sizeof(*grown));
	change->units = grown;
	change->unit_count = count;
}

/* Forgets what the server has, so that everything is sent again. */
static void
change_forget(
	struct rf_change *change)
{
	change->cursor = 0;
	if (change->units != NULL)
		memset(change->units, 0, (size_t)change->unit_count * sizeof(*change->units));
}

/* Forgets the units that a file of size bytes no longer holds whole. */
static void
change_forget_beyond(
	struct rf_change *change,
	uint64_t size)
{
	uint64_t unit;

	for (unit = 0; unit < change->unit_count; unit++) {
		if (change->units[unit].length != 0 && unit * RF_UNIT + change->units[unit].length > size)
			change->units[unit].length = 0;
	}
}

/* Takes one change after another and does what it needs, until the halt. */
static void *
change_sender_main(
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
		now_ms = change_now_ms();
		wake_ms = now_ms + poll_ms;
		change = change_pick(changes, connected, now_ms, &wake_ms, &put_away);
		if (change == NULL) {
			changes->idle++;
			if (changes->list == NULL)
				(void)pthread_cond_wait(&changes->wake, &changes->lock);
			else
				change_wait(changes, wake_ms);
			changes->idle--;
			(void)pthread_mutex_unlock(&changes->lock);
			continue;
		}
		change->busy = 1;
		if (put_away != 0)
			change->ending = 1;

		(void)pthread_mutex_unlock(&changes->lock);

		freed = change_run(sender, change, put_away, connected);
		if (freed == 0) {
			(void)pthread_mutex_lock(&changes->lock);

			change_give_back(changes, change);

			(void)pthread_mutex_unlock(&changes->lock);
		}

		/* The fsyncs are told once the change is free to be used again. */
		answers = sender->answers;
		sender->answers = NULL;
		change_deliver(answers);
	}

	return NULL;
}

/*
 * Chooses the change a sender takes next, an fsync's first and then the one
 * that waited longest; NULL when there is none, with *wake_ms made earlier
 * when one becomes due.  The lock is held.
 */
static struct rf_change *
change_pick(
	struct rf_changes *changes,
	int connected,
	int64_t now_ms,
	int64_t *wake_ms,
	int *put_away)
{
	struct rf_change *change;
	struct rf_change *best;
	struct change_waiter *waiter;
	int best_put_away;
	int best_waiting;
	int waiting;
	int disk;
	int net;
	int end;

	best = NULL;
	best_put_away = 0;
	best_waiting = 0;
	for (change = changes->list; change != NULL; change = change->next) {
		if (change->busy != 0 || change->wanted != 0)
			continue;
		if (connected != 0 && change->offline != 0) {
			change->offline = 0;
			change->due_ms = now_ms;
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
			if (change->unwanted != 0 || change->sent != 0 || change->unflushed != 0)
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

	/* Succeeded: the change, or NULL. */
	return best;
}

/* Tells whether an fsync waits on a change no sender can take, so that this one gives way.  The lock is held. */
static int
change_more_urgent(
	struct rf_changes *changes,
	struct rf_change *change)
{
	struct rf_change *other;
	int64_t now_ms;
	int wants;

	if (change->waiters != NULL || changes->idle != 0)
		return 0;

	now_ms = change_now_ms();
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
	int connected)
{
	struct rf_changes *changes;
	int go;
	int error;
	int freed;

	changes = sender->changes;
	if (put_away != 0) {
		freed = change_put_away(changes, change, &sender->answers);
		return freed;
	}

	error = change_disk(changes, change, &sender->answers);
	if (error != 0)
		return 0;

	/* The sending waits for a connection, its time and nobody that wants the change. */
	(void)pthread_mutex_lock(&changes->lock);

	go = change_wants_send(change);
	if (go != 0 && connected == 0) {
		change->offline = 1;
		go = 0;
	}
	if (changes->halting != 0 || change->wanted != 0 || change->due_ms > change_now_ms())
		go = 0;

	(void)pthread_mutex_unlock(&changes->lock);

	if (go == 0)
		return 0;

	freed = change_send(sender, change);
	return freed;
}

/*
 * The disk's part of a change the caller has: the bytes are flushed for the
 * fsyncs, and, once released, the record says CLOSED, only after the flush
 * went well.  A CLOSED change discards what it holds.  Returns the errno that
 * blocked it.
 */
static int
change_disk(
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
	int error;

	/* What there is to do, and the fsyncs that are waiting for it. */
	(void)pthread_mutex_lock(&changes->lock);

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

	error = rf_edits_sync(changes->options.edits, change->edit);
	if (error != 0) {
		/* The record stays OPEN; the fsync that waits, or the next one, is told. */
		error = EIO;
		(void)pthread_mutex_lock(&changes->lock);

		change->blocked = error;
		change->unflushed = 1;
		if (change->waiters == NULL)
			change->latched = error;
		change_answer_all(change, error, answers);

		(void)pthread_mutex_unlock(&changes->lock);

		return error;
	}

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
		error = change_modify_error(error);
		(void)pthread_mutex_lock(&changes->lock);

		/* The record on the disk may say CLOSED: it is made to say OPEN before any write. */
		change->record_unsure = 1;

		/* Without room it is tried again in a while; anything else waits to be asked. */
		if (error == ENOSPC) {
			change_back_off(change, changes->options.retry_ms, changes->options.retry_ms * CHANGE_BACKOFF_MOST);
			change->disk_due_ms = change->due_ms;
		} else {
			change->blocked = error;
			change->unflushed = 1;
		}
		change_answer_all(change, error, answers);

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
	change_fit(change, size);

	closed = 0;
	memset(&info, 0, sizeof(info));
	error = change_open(changes, change);
	if (error == 0)
		error = change_units(sender, change, size);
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
static int
change_enter(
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

	/* Succeeded: change_leave_call must follow. */
	return 0;
}

/* Ends a call of the backend for a change. */
static void
change_leave_call(
	struct rf_changes *changes,
	struct rf_change *change,
	struct rf_turn *turn,
	int error)
{
	(void)pthread_mutex_lock(&changes->lock);

	change->turn = NULL;
	change->writing = 0;
	if (error == 0)
		change->moved_ms = change_now_ms();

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
		error = change_enter(changes, change, &turn, 0);
		if (error != 0)
			return error;
		file = NULL;
		error = backend->open_file(turn.object, &turn.call, change->edit->path, RF_OPEN_WRITE, 0, &info, &file);
		change_leave_call(changes, change, &turn, error);
		if (error != 0)
			return error;
		change->file = file;
		change->generation = turn.generation;
		change->written = 0;

		/* What an earlier handle sent without telling may or may not be there: send it all. */
		if (change->edit->sending != 0 && change->known == 0)
			change_forget(change);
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

/* Writes the units whose hash differs from what the server has, up to 1 MiB at a time. */
static int
change_units(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t size)
{
	struct rf_changes *changes;
	struct change_unit batch[CHANGE_BATCH];
	uint8_t *place;
	uint64_t total;
	uint64_t unit;
	uint64_t first;
	uint8_t hash[CHANGE_HASH_SIZE];
	size_t length;
	size_t got;
	unsigned count;
	int compared;
	int same;
	int stop;
	int error;

	changes = sender->changes;
	total = change_units_of(size);

	/* The bytes compared already count until a release or an fsync asks for what is there now. */
	(void)pthread_mutex_lock(&changes->lock);

	if (change->cursor_epoch != change->epoch || change->cursor_asks != change->asks) {
		change->cursor = 0;
		change->cursor_epoch = change->epoch;
		change->cursor_asks = change->asks;
	}

	(void)pthread_mutex_unlock(&changes->lock);

	first = 0;
	count = 0;
	for (unit = change->cursor; unit < total; unit++) {
		/* A long comparing stops for a halt and for who wants the change. */
		(void)pthread_mutex_lock(&changes->lock);

		stop = changes->halting != 0 || change->wanted != 0;

		(void)pthread_mutex_unlock(&changes->lock);

		if (stop != 0)
			return CHANGE_YIELD;

		length = RF_UNIT;
		if (size - unit * RF_UNIT < RF_UNIT)
			length = (size_t)(size - unit * RF_UNIT);
		place = sender->buffer + (size_t)count * RF_UNIT;
		error = change_pread(change->descriptor, place, length, unit * RF_UNIT, &got);
		if (error != 0)
			return EIO;
		if (got == 0)
			break;
		change_hash(place, got, hash);

		/* What the server already has is passed over. */
		same = 0;
		if (unit < change->unit_count && change->units[unit].length == got) {
			compared = memcmp(change->units[unit].hash, hash, CHANGE_HASH_SIZE);
			same = compared == 0;
		}
		if (same == 0) {
			if (count == 0)
				first = unit;
			batch[count].length = (uint32_t)got;
			memcpy(batch[count].hash, hash, CHANGE_HASH_SIZE);
			count++;
		}

		/* The run goes when it ends, is full, or the file does. */
		if (count != 0 && (same != 0 || count == CHANGE_BATCH || got < RF_UNIT || unit + 1U == total)) {
			error = change_write(sender, change, first, count, batch);
			if (error != 0)
				return error;
			count = 0;
		}
		change->cursor = count != 0 ? first : unit + 1U;
		if (got < length)
			break;
	}
	if (count != 0) {
		error = change_write(sender, change, first, count, batch);
		if (error != 0)
			return error;
	}

	/* Succeeded: the server has every unit that differed. */
	return 0;
}

/* Sends one run of units, whose bytes begin at the start of the buffer. */
static int
change_write(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t first,
	unsigned count,
	const struct change_unit *batch)
{
	struct rf_changes *changes;
	const struct rf_backend *backend;
	struct rf_turn turn;
	uint64_t offset;
	uint64_t length;
	unsigned index;
	int give_way;
	int error;

	changes = sender->changes;

	/* Gives way to a halt, to who wants the change, and to a waiting fsync. */
	(void)pthread_mutex_lock(&changes->lock);

	give_way = changes->halting != 0 || change->wanted != 0 || change_more_urgent(changes, change) != 0;

	(void)pthread_mutex_unlock(&changes->lock);

	if (give_way != 0)
		return CHANGE_YIELD;

	error = change_mark_sending(changes, change);
	if (error != 0)
		return error;

	length = 0;
	for (index = 0; index < count; index++)
		length += batch[index].length;
	offset = first * RF_UNIT;

	backend = rf_server_backend(changes->options.server);
	error = change_enter(changes, change, &turn, 1);
	if (error != 0)
		return error;
	change->written = 1;
	error = backend->write(turn.object, &turn.call, change->file, offset, sender->buffer, (size_t)length);
	change_leave_call(changes, change, &turn, error);
	if (error != 0) {
		/* How much arrived is not known. */
		for (index = 0; index < count; index++) {
			if (first + index < change->unit_count)
				change->units[first + index].length = 0;
		}
		change->server_size = CHANGE_UNKNOWN;
		return error;
	}

	/* The server has these hashes now, taken from what was sent. */
	for (index = 0; index < count; index++) {
		if (first + index < change->unit_count)
			change->units[first + index] = batch[index];
	}
	if (change->server_size != CHANGE_UNKNOWN && offset + length > change->server_size)
		change->server_size = offset + length;

	/* Succeeded: the run is on the server. */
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

	error = change_mark_sending(changes, change);
	if (error != 0)
		return error;

	backend = rf_server_backend(changes->options.server);
	error = change_enter(changes, change, &turn, 0);
	if (error != 0)
		return error;
	change->written = 1;
	error = backend->resize(turn.object, &turn.call, change->file, size);
	change_leave_call(changes, change, &turn, error);
	if (error != 0) {
		change->server_size = CHANGE_UNKNOWN;
		return error;
	}

	/* What was cut off the server no longer has. */
	change_forget_beyond(change, size);
	change->server_size = size;

	/* Succeeded: the server's file has the size. */
	return 0;
}

/* Saves that the server may hold a part of the change, before the first call that changes its file. */
static int
change_mark_sending(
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
	error = change_enter(changes, change, &turn, 0);
	if (error != 0)
		return error;
	error = backend->flush(turn.object, &turn.call, change->file);
	change_leave_call(changes, change, &turn, error);
	if (error != 0) {
		change_forget(change);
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
	error = change_enter(changes, change, &turn, 0);
	if (error != 0)
		return error;
	memset(&last, 0, sizeof(last));
	error = backend->close_file(turn.object, &turn.call, change->file, &last);
	change->file = NULL;
	change_leave_call(changes, change, &turn, error);
	if (error != 0) {
		/* A close that failed may still tell what the handle held. */
		change_take_close(changes, change, &last);
		change_forget(change);
		change->server_size = CHANGE_UNKNOWN;
		return error;
	}
	if (last.kind != RF_KIND_FILE || last.size != size) {
		change_forget(change);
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
		change_forget(change);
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
		error = change_enter(changes, change, &turn, 0);
		if (error != 0)
			return error;

		/* Whether it was taken is told by the look, this one or a later one. */
		change->timed = 1;
		change->timed_at = modified;
		error = backend->set(turn.object, &turn.call, change->edit->path, RF_SET_MODIFIED, &timed);
		change_leave_call(changes, change, &turn, error);

		error = change_look(changes, change, info);
		if (error == 0)
			error = change_checked(changes, change, info, size);
		if (error != 0) {
			change_forget(change);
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
	error = change_enter(changes, change, &turn, 0);
	if (error != 0)
		return error;
	error = backend->look(turn.object, &turn.call, change->edit->path, 1, info);
	change_leave_call(changes, change, &turn, error);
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
	int error;

	error = rf_edits_save(changes->options.edits, change->edit);
	if (error == ENOSPC || error == EDQUOT)
		return CHANGE_DISK_FULL;
	if (error != 0)
		return change_modify_error(error);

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
			change_answer(waiter, 0, &sender->answers);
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
	change_answer_all(change, 0, &sender->answers);
	freed = change->users == 0 && change->wanted == 0;
	if (freed != 0)
		change->ending = 1;

	(void)pthread_mutex_unlock(&changes->lock);

	if (freed != 0) {
		freed = change_put_away(changes, change, &sender->answers);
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
	now_ms = change_now_ms();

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
			change_answer(waiter, told, &sender->answers);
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
	until_ms = change_now_ms() + CHANGE_TAKE_MS;
	for (;;) {
		error = change_enter(changes, change, &turn, 0);
		if (error != CHANGE_LATER || change_now_ms() >= until_ms ||
		    rf_server_phase(changes->options.server) != RF_PHASE_CONNECTED)
			break;
		(void)pthread_mutex_lock(&changes->lock);

		change_wait(changes, change_now_ms() + CHANGE_STANDING_MS);

		(void)pthread_mutex_unlock(&changes->lock);
	}
	if (error == 0) {
		memset(&info, 0, sizeof(info));
		error = backend->close_file(turn.object, &turn.call, change->file, &info);
		change_leave_call(changes, change, &turn, error);
		change_take_close(changes, change, &info);
	}

	/* A file that could not be closed goes with its connection. */
	change->file = NULL;
	change->written = 0;
	if (error == 0 && keep != 0)
		change->known = 1;
	else
		change_forget(change);
}

/*
 * Ends a change the server has, or that nobody wants, that no content uses;
 * the caller has it and set ending.  Returns 1 when it was freed; a failure to
 * put it away keeps it, to be tried later.
 */
static int
change_put_away(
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

	change_unlink(changes, change);
	change_answer_all(change, 0, answers);
	(void)pthread_cond_broadcast(&changes->wake);

	(void)pthread_mutex_unlock(&changes->lock);

	change_free(change);
	changes->options.ended(changes->options.context, node);

	/* Succeeded: the change is gone. */
	return 1;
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
		now_ms = change_now_ms();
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
				change_answer(waiter, error, &answers);
			}
		}

		/* With no change there is nothing to time out: sleeps until one is made. */
		if (answers == NULL && changes->list == NULL)
			(void)pthread_cond_wait(&changes->wake, &changes->lock);
		else if (answers == NULL)
			change_wait(changes, wake_ms);

		(void)pthread_mutex_unlock(&changes->lock);

		change_deliver(answers);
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
			change_wait(changes, change_now_ms() + CHANGE_POLL_MS);
		change->busy = 1;
		end = put_away != 0 && change->users == 0 && change->wanted == 0 &&
		      (change->unwanted != 0 || change->sent != 0);
		if (end != 0)
			change->ending = 1;

		(void)pthread_mutex_unlock(&changes->lock);

		answers = NULL;
		freed = 0;
		if (end != 0)
			freed = change_put_away(changes, change, &answers);
		else
			(void)change_disk(changes, change, &answers);

		(void)pthread_mutex_lock(&changes->lock);

		if (freed == 0)
			change_give_back(changes, change);

		(void)pthread_mutex_unlock(&changes->lock);

		change_deliver(answers);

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

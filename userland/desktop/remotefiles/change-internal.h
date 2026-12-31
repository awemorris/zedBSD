/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What change.c, change-send.c, change-file.c, change-units.c and
 * change-reconcile.c share: a change, the changes of one mount, and the
 * functions one of them calls in another.  Only those five files include
 * this.
 *
 * One lock, changes->lock, guards the list of the changes and their flags; it
 * is the last lock taken, and nothing of the disk, the backend or a callback
 * is called with it held (but fstat, which reads the inode in memory).  The
 * record, the hashes and the server's file of a change belong to the thread
 * that set its busy flag; only the open file of a change that a truncating
 * open holds back is moved, under the lock, to the newer one.  A change is
 * freed only by the thread that set ending, when no content uses it and
 * nobody waits for it.
 */

#ifndef REMOTEFILES_CHANGE_INTERNAL_H
#define REMOTEFILES_CHANGE_INTERNAL_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/remotefiles/change.h"
#include "userland/desktop/remotefiles/edit-hash.h"

/* The most units a change keeps hashes of, 16 GiB of them; a unit past them is always sent. */
#define CHANGE_UNITS_MOST	(UINT64_C(16) * 1024U * 1024U * 1024U / RF_UNIT)

/* The units one write sends at the most: 1 MiB. */
#define CHANGE_BATCH		16U

/* How many times a change is tried again after EIO before it is blocked. */
#define CHANGE_EIO_MOST		3U

/* The longest wait between tries, in retry_ms: after what passes, and after EBUSY, whose first is five. */
#define CHANGE_BACKOFF_MOST	30
#define CHANGE_HELD_FIRST	5
#define CHANGE_HELD_MOST	300

/* How long a MODIFY or a truncating open waits for a change a sender has, within the 30 s the kernel gives them. */
#define CHANGE_TAKE_MS		25000

/* How often a sleeping sender or watcher looks at the connection at the least. */
#define CHANGE_POLL_MS		1000

/* How long a change waits for a connection that is being checked. */
#define CHANGE_STANDING_MS	100

/* A round stopped without a failure: to be taken up again at once, or after a little while. */
#define CHANGE_YIELD		(-1)
#define CHANGE_LATER		(-2)

/* A record could not be saved, for want of room on this disk or for a failure that passes; the server's being full is ENOSPC. */
#define CHANGE_DISK_FULL	(-3)

/* The longest wait for a flush, and the bytes a second a slow server is trusted to put on its disk. */
#define CHANGE_FLUSH_MOST_MS	600000
#define CHANGE_FLUSH_RATE	(1024U * 1024U)

/* A size that is not known. */
#define CHANGE_UNKNOWN		UINT64_MAX

/* What a sender does with a change. */
enum change_job {
	CHANGE_JOB_ROUND,	/* the disk's part, then a round of sending */
	CHANGE_JOB_PUT_AWAY,	/* ends it */
	CHANGE_JOB_GROW,	/* what a file still written grew by */
	CHANGE_JOB_CLOSE,	/* closes an open file left to be closed */
	CHANGE_JOB_TELL		/* nothing but the telling: a part is on a server that is gone */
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
	int unflushed;			/* the record could not be made durable */
	int doubtful;			/* the disk may have lost bytes: never sent, nor called whole */
	int record_unsure;		/* the record on the disk may say SENT */
	int busy;			/* a thread has the record, the hashes and the server's file */
	int ending;			/* the busy thread frees it */
	unsigned wanted;		/* threads that wait for it */
	struct rf_turn *turn;		/* the backend call under way; NULL: none */
	int closing;			/* that call is a close, which is not given up for a taker */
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
	int leaving;			/* the open file is only to be closed, for its version */
	int trusted;			/* what the server said it took through it did arrive: the hashes hold once it is closed */
	int64_t leave_due_ms;		/* when the close is tried again */
	int borrowed;			/* file is the one of the change it holds directly, taken over */
	struct rf_version older_seen;	/* that one's seen when file was taken over */
	int owed;			/* the close of that file took a version of that one's writing: */
	struct rf_version owed_seen;	/* given back to it, should this one be thrown away unused */
	int written;			/* something was sent through file since seen was taken from it */
	int known;			/* the hashes hold although sending is set: the handle was closed and told its version */
	uint64_t size_low;		/* the server's file is at least this long, if only the change wrote it */
	uint64_t size_high;		/* and at most this; the same as size_low: known */
	uint64_t restore_size;		/* the server's file up to here is as it was before anything was sent, which was all of it; CHANGE_UNKNOWN */
	uint64_t loose;			/* bytes written since a flush last went well */
	int touched;			/* a call that changes the server's file was about to be made */
	struct rf_unit_hash *units;	/* what the server is known to have of each unit; a length of 0 is not known */
	uint64_t unit_count;
	struct rf_marks *marks;		/* what the server had and was sent, on this disk; NULL: not open */
	int readable;			/* the open file may be read */
	int gave_up;			/* the units not known are not asked for any more: no time, or the server refused */
	int fresh;			/* hashes were read from the server that marks does not have yet */
	int resend;			/* a flush or a close failed: what the server has may not be on its disk, so it is not read back until a flush goes well */
	uint64_t asks;			/* one more at each fsync that has to wait */
	uint64_t cursor;		/* the units before it the server has, as of cursor_epoch and cursor_asks */
	uint64_t cursor_epoch;
	uint64_t cursor_asks;
	uint64_t checked;		/* the units before it were found the change's own at checked_seen, and units holds their hashes; 0: no comparing is under way */
	struct rf_version checked_seen;
	int64_t grow_due_ms;		/* when what the file grew by is sent next */
	int grow_off;			/* the server's file is not the known one: nothing is sent while it grows */
	int settled;			/* rf_changes_halt or close has seen it */
	int partial;			/* the record's sending when it was last looked at, for the list and the telling */
	int failed;			/* the last round stopped by a failure that passes */
	int went_through;		/* a round reached its end since the last telling */
	int told_error;			/* what was last told of it (struct rf_change_state) */
	int told_partial;
	int told_doubtful;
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

/* change.c: the clock, the list and the answers to the fsyncs. */
int64_t rf_change_now_ms(void);
void rf_change_wait(struct rf_changes *changes, int64_t until_ms);
int rf_change_modify_error(int error);
int rf_change_passes(int error);	/* 1: a failure of the disk that loses nothing and passes */
void rf_change_give_back(struct rf_changes *changes, struct rf_change *change);
void rf_change_unlink(struct rf_changes *changes, struct rf_change *change);
void rf_change_free(struct rf_change *change);
void rf_change_answer(struct change_waiter *waiter, int error, struct change_waiter **answers);
void rf_change_answer_all(struct rf_change *change, int error, struct change_waiter **answers);
void rf_change_deliver(struct change_waiter *answers);
void rf_change_move_waiters(struct rf_change *from, struct rf_change *to);

/* change-send.c: the senders and the calls of one round. */
void *rf_change_sender_main(void *argument);
int rf_change_disk(struct rf_changes *changes, struct rf_change *change, struct change_waiter **answers);
int rf_change_put_away(struct rf_changes *changes, struct rf_change *change, struct change_waiter **answers);
int rf_change_more_urgent(struct rf_changes *changes, struct rf_change *change);

/* change-file.c: the server's file of a change: its handle, and the version that is the change's own. */
int rf_change_enter(struct rf_changes *changes, struct rf_change *change, struct rf_turn *turn, int64_t patience_ms, int closing);
int64_t rf_change_flush_ms(const struct rf_changes *changes, const struct rf_change *change);	/* for a flush, or a close that may wait for one */
void rf_change_leave_call(struct rf_changes *changes, struct rf_change *change, struct rf_turn *turn, int error);
int rf_change_mark_sending(struct rf_changes *changes, struct rf_change *change);
unsigned rf_change_can(struct rf_changes *changes);
int rf_change_open_file(struct change_sender *sender, struct rf_change *change);	/* open, in a version the change knows; one it does not know, with a part sent, is compared */
int rf_change_resize_file(struct change_sender *sender, struct rf_change *change, uint64_t size);
int rf_change_begin_write(struct rf_changes *changes, struct rf_change *change, uint64_t target);	/* before every write and resize: the first of a round keeps what the server has on this disk and then finds its file still seen; target: how long the round leaves it */
int rf_change_of_connection(int error);	/* 1: the connection's, or a stop of the round; 0: the server's answer about the file */
int rf_change_look_name(struct rf_changes *changes, struct rf_change *change, struct rf_info *info);
int rf_change_check_name(struct rf_changes *changes, struct rf_change *change, uint64_t size, struct rf_info *info);	/* the name shows seen; EIO for another size, else ESTALE */
int rf_change_look_handle(struct rf_changes *changes, struct rf_change *change);	/* asks the open file and takes its version when it is the change's own */
int rf_change_close_file(struct rf_changes *changes, struct rf_change *change);	/* closes it and takes the version told, when it is the change's own */
int rf_change_save_record(struct rf_changes *changes, struct rf_change *change);
int rf_change_restore(struct change_sender *sender, struct rf_change *change);	/* cuts off what the file grew by; 0: done, or nothing to do; ESTALE: it is another's */
void rf_change_leave_file(struct rf_changes *changes, struct rf_change *change, int trusted);	/* no more is written through it; closed now when that needs no waiting */
int rf_change_close_left(struct rf_changes *changes, struct rf_change *change);	/* 0: nothing is left open; CHANGE_LATER: not yet */
void rf_change_inherit(struct rf_change *change);	/* takes over the open file of an older change it holds; the lock is held */

/* change-units.c: the hashes of the units, and the sending of those that differ. */
void rf_change_hash_base(struct rf_changes *changes, struct rf_change *change);
void rf_change_fit(struct rf_change *change, uint64_t size);
void rf_change_forget(struct rf_change *change);
void rf_change_forget_beyond(struct rf_change *change, uint64_t size);
int rf_change_send_units(struct change_sender *sender, struct rf_change *change, uint64_t size);
int rf_change_send_grown(struct change_sender *sender, struct rf_change *change, uint64_t from, uint64_t end, int growing);	/* bytes; growing: whole units only, and stops for an fsync and a release too */
int rf_change_learn(struct change_sender *sender, struct rf_change *change, uint64_t size, int growing);	/* reads from the server the units below size whose hashes are not known; 0, CHANGE_YIELD, CHANGE_LATER or an errno of the connection */
int rf_change_read_head(struct change_sender *sender, struct rf_change *change, uint64_t offset, int *known);	/* the server's bytes from the start of offset's unit to offset, to the start of the buffer; *known 0: it cannot be read; 0 or as rf_change_learn */
void rf_change_keep_known(struct rf_change *change);	/* writes to marks the known units as what the server had */
int rf_change_keep_after(struct rf_change *change, uint64_t first, unsigned count, const struct rf_unit_hash *after);	/* writes to marks what the units from first hold before and after a write or a cut; 0, or CHANGE_DISK_FULL: marks that failed could not be taken away */
int rf_change_pread(int descriptor, uint8_t *bytes, size_t size, uint64_t offset, size_t *got);	/* up to size bytes; less only at the end of the file */
int rf_change_read_server(struct change_sender *sender, struct rf_change *change, uint64_t offset, uint64_t length, uint64_t *reached);	/* the server's bytes to the start of the buffer; *reached: how many came from the start */

/* change-reconcile.c: the comparing of the server's file after a round was cut off. */
int rf_change_reconcile(struct change_sender *sender, struct rf_change *change, struct rf_info *info);	/* 0: seen and the hashes are of what is there; ESTALE: it is another's; else CHANGE_YIELD or an errno, and it is tried again */
int rf_change_piece_own(const uint8_t *server, size_t length, const uint8_t *local, size_t local_length, const struct rf_unit_marks *marked, unsigned piece);	/* 1: a piece of the server's file is the change's own */
int rf_change_size_own(uint64_t size, uint64_t base, uint64_t target);	/* 1: a round that found base bytes and leaves target could have left size */

#endif

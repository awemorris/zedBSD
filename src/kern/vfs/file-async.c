/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Asynchronous notification of readiness: the owner of an open file whose
 * O_ASYNC status flag is set receives SIGIO when the file becomes ready.
 *
 * O_ASYNC and FIOASYNC are not in POSIX.  BSD sends SIGIO to the process or
 * the process group that F_SETOWN named when a socket, a pipe or a terminal
 * becomes readable or writable, and this follows it.
 *
 * A file type says which object its readiness hangs on (the key its poll
 * operation names to poll_wait_object).  Every readiness change calls
 * poll_notify_object() with that key, and poll_notify_object() calls
 * file_async_notify().  A caller of poll_notify_object() may hold locks that
 * rank below the poll channel, which is below the process tree lock a signal
 * needs, so the signal is not sent from there.  The change is only recorded
 * in the registry and a kernel thread sends the signals.
 */

#include "kern/file-async.h"
#include "kern/atomic.h"
#include "kern/file.h"
#include "kern/kmem.h"
#include "kern/lock.h"
#include "kern/process.h"
#include "kern/sched.h"
#include "kern/signal.h"
#include "kern/thread.h"
#include "kern/waitq.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/signal.h>

/* The most owners one pass of the worker collects before it sends. */
#define FILE_ASYNC_BATCH 32

/*
 * One open file that asks to be told of its object's readiness.
 *
 * The entry lives from the moment O_ASYNC is set until it is cleared or the
 * file's last reference goes, whichever comes first.  The file pointer is
 * only compared and read for its owner under the registry lock; it holds no
 * reference.
 */
struct file_async_entry {
	const void *key;
	struct file *file;
	unsigned pending;
	struct file_async_entry *next;
};

/*
 * The entries of every file that has O_ASYNC set, with the lock that guards
 * the list, each entry's pending mark and the worker's state.  The lock
 * takes no other lock while it is held.
 */
static struct spinlock file_async_lock;

static struct file_async_entry *file_async_entries;

/*
 * How many entries the list holds.  A notification that finds it zero returns
 * without taking the lock, which keeps the common case of no O_ASYNC file at
 * one load on every readiness change.
 */
static atomic_uint_t file_async_count;

/*
 * Wakes the worker.  It sleeps on it with the registry lock as its condition
 * lock, and a change that comes between its collection and its sleep moves
 * the sequence and keeps it from sleeping.
 */
static struct wait_queue file_async_waitq;

/*
 * Whether the worker thread has been created, under the registry lock.  It is
 * created on the first use of O_ASYNC, once threads exist.
 */
static int file_async_started;

static void file_async_worker(void *argument);
static int file_async_ensure_worker(void);
static int file_async_send(int owner);

/*
 * Initializes the registry of files that follow readiness.
 */
void
file_async_init(
	void)
{
	/* The registry starts empty, and its worker starts on first use. */
	spin_init(&file_async_lock, LOCK_RANK_FILE_ASYNC, "file async notify");
	waitq_init(&file_async_waitq, "file async notify");
	file_async_entries = NULL;
	file_async_started = 0;
	atomic_store_release(&file_async_count, 0U);
}

/*
 * Turns asynchronous notification of a file on or off.
 *
 * A file that cannot name an object to follow answers ENOTTY, the answer a
 * file gives to a request it does not know.  Turning on what is on, or off
 * what is off, changes nothing.  The file's status flag O_ASYNC says which
 * state it is in.
 */
int
file_async_set(
	struct file *file,
	int enable)
{
	struct file_async_entry *entry;
	struct file_async_entry *found;
	struct file_async_entry **link;
	const void *key;
	unsigned long irq;
	int flags;
	int error;

	/* A file that does not name an object to follow cannot notify. */
	if (file == NULL)
		return EBADF;
	if (file->f_ops == NULL || file->f_ops->async_key == NULL)
		return ENOTTY;

	/* Serializes the changes of one file, so the flag and the entry agree. */
	mutex_lock(&file->f_lock);

	flags = file_status_flags_get(file);

	/* Turning on what is on, or off what is off, is already done. */
	if (enable != 0 && (flags & O_ASYNC) != 0) {
		mutex_unlock(&file->f_lock);
		return 0;
	}
	if (enable == 0 && (flags & O_ASYNC) == 0) {
		mutex_unlock(&file->f_lock);
		return 0;
	}

	/* Turning off removes the entry and clears the flag. */
	if (enable == 0) {
		found = NULL;

		/* Takes the file's entry out of the list. */
		irq = spin_lock_irqsave(&file_async_lock);

		link = &file_async_entries;
		while (*link != NULL) {
			if ((*link)->file == file) {
				found = *link;
				*link = found->next;
				break;
			}
			link = &(*link)->next;
		}
		/* Counts the entry out, so a change finds one follower fewer. */
		if (found != NULL)
			atomic_fetch_add_relaxed(&file_async_count, (unsigned)-1);

		spin_unlock_irqrestore(&file_async_lock, irq);

		/* The flag says the file no longer asks to be told. */
		kern_free(found);
		file_status_flags_update(file, O_ASYNC, 0);
		mutex_unlock(&file->f_lock);
		return 0;
	}

	/*
	 * Names the object whose changes tell the file's readiness.  A file
	 * type that can be followed in general may have no object for this
	 * file (a device that is not a terminal, a socket not yet attached),
	 * and answers as a file that cannot be followed at all.
	 */
	key = file->f_ops->async_key(file);
	if (key == NULL) {
		mutex_unlock(&file->f_lock);
		return ENOTTY;
	}

	/* Makes the entry before taking the lock, which allows no allocation. */
	entry = kern_malloc(sizeof(*entry));
	if (entry == NULL) {
		mutex_unlock(&file->f_lock);
		return ENOMEM;
	}
	entry->key = key;
	entry->file = file;
	entry->pending = 0;

	/* Starts the worker that sends the signals, on the first use. */
	error = file_async_ensure_worker();
	if (error != 0) {
		kern_free(entry);
		mutex_unlock(&file->f_lock);
		return error;
	}

	/*
	 * Publishes the entry, which counts one follower more, and then the
	 * flag that says the file asks to be told.
	 */
	irq = spin_lock_irqsave(&file_async_lock);

	entry->next = file_async_entries;
	file_async_entries = entry;
	atomic_fetch_add_relaxed(&file_async_count, 1U);

	spin_unlock_irqrestore(&file_async_lock, irq);

	file_status_flags_update(file, O_ASYNC, O_ASYNC);
	mutex_unlock(&file->f_lock);

	/* Succeeded: the file's owner is told of its readiness from now on. */
	return 0;
}

/*
 * Removes every entry of a file that is going away.
 *
 * It may be called more than once, and for a file that has none.
 */
void
file_async_forget(
	struct file *file)
{
	struct file_async_entry *entry;
	struct file_async_entry *removed;
	struct file_async_entry **link;
	unsigned long irq;
	unsigned count;

	removed = NULL;
	count = 0;

	/* Takes the file's entries out of the list. */
	irq = spin_lock_irqsave(&file_async_lock);

	link = &file_async_entries;
	while (*link != NULL) {
		entry = *link;
		if (entry->file != file) {
			link = &entry->next;
			continue;
		}
		*link = entry->next;
		entry->next = removed;
		removed = entry;
		count++;
	}
	if (count != 0)
		atomic_fetch_add_relaxed(&file_async_count, (unsigned)0 - count);

	spin_unlock_irqrestore(&file_async_lock, irq);

	/* Frees them outside the lock. */
	while (removed != NULL) {
		entry = removed;
		removed = entry->next;
		kern_free(entry);
	}
}

/*
 * Records that an object became ready and wakes the worker that tells the
 * owners of the files that follow it.
 */
void
file_async_notify(
	const void *key)
{
	struct file_async_entry *entry;
	unsigned long irq;
	int marked;

	/* Most of the time no file asks to be told, and nothing is taken. */
	if (atomic_load_acquire(&file_async_count) == 0U)
		return;

	/* Marks the entries that follow the object. */
	marked = 0;

	irq = spin_lock_irqsave(&file_async_lock);

	for (entry = file_async_entries; entry != NULL; entry = entry->next) {
		if (entry->key != key)
			continue;
		entry->pending = 1;
		marked = 1;
	}

	spin_unlock_irqrestore(&file_async_lock, irq);

	/* Wakes the worker once the lock is no longer held. */
	if (marked != 0)
		waitq_wake_all(&file_async_waitq);
}

/*
 * Starts the worker thread the first time it is needed.
 */
static int
file_async_ensure_worker(
	void)
{
	struct thread *thread;
	unsigned long irq;
	int start;
	int error;

	/* Notes whether this call is the one that starts it. */
	irq = spin_lock_irqsave(&file_async_lock);

	start = file_async_started == 0;
	if (start)
		file_async_started = 1;

	spin_unlock_irqrestore(&file_async_lock, irq);

	/* The worker is already there. */
	if (!start)
		return 0;

	/* Creates the worker; a failure lets the next use try again. */
	error = kthread_create(file_async_worker, NULL, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0) {
		irq = spin_lock_irqsave(&file_async_lock);
		file_async_started = 0;
		spin_unlock_irqrestore(&file_async_lock, irq);
		return error;
	}

	/* Lets the worker run. */
	thread_start(thread);

	/* Succeeded: the worker runs. */
	return 0;
}

/*
 * Sends SIGIO to the owner an entry's file names: a process when positive,
 * every process of a group when negative.  F_SETOWN checked that the owner
 * is in the session of the caller that named it.
 */
static int
file_async_send(
	int owner)
{
	struct process *process;

	/* A positive owner is one process, which may be gone by now. */
	if (owner > 0) {
		process = process_find_ref((pid_t)owner);
		if (process == NULL)
			return ESRCH;
		(void)signal_send_process(process, SIGIO);
		process_release(process);
		return 0;
	}

	/* A negative owner is a process group, whatever its session. */
	if (owner < 0)
		return process_signal_pgrp_id((pid_t)-owner, SIGIO);

	/* No owner is named: nobody is told. */
	return 0;
}

/*
 * The worker: sends SIGIO to the owners of the files that became ready.
 */
static void
file_async_worker(
	void *argument)
{
	struct file_async_entry *entry;
	unsigned long irq;
	uint64_t sequence;
	int owners[FILE_ASYNC_BATCH];
	int owner;
	int count;
	int index;
	int known;

	(void)argument;

	/* Runs for the life of the kernel. */
	for (;;) {
		count = 0;

		/* Collects the owners of the files that became ready, and clears their marks. */
		irq = spin_lock_irqsave(&file_async_lock);
		sequence = waitq_sequence(&file_async_waitq);

		for (entry = file_async_entries;
		     entry != NULL && count < FILE_ASYNC_BATCH;
		     entry = entry->next) {
			if (entry->pending == 0)
				continue;
			entry->pending = 0;
			owner = atomic_int_load_acquire(&entry->file->f_signal_owner);
			if (owner == 0)
				continue;

			/* One signal is enough for an owner that several files name. */
			known = 0;
			for (index = 0; index < count; index++) {
				if (owners[index] == owner)
					known = 1;
			}
			if (known == 0) {
				owners[count] = owner;
				count++;
			}
		}

		/* Nothing is left to send: sleeps until a change is recorded. */
		if (count == 0) {
			(void)waitq_sleep(&file_async_waitq, &file_async_lock,
			    sequence, 0, 0);
		}

		spin_unlock_irqrestore(&file_async_lock, irq);

		/* Sends outside the lock, which a signal's own locks rank above. */
		for (index = 0; index < count; index++)
			(void)file_async_send(owners[index]);
	}
}

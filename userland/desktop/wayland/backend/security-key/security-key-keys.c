/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keys an operation holds: the listing (the nodes have no event a
 * program can wait on), each new node opened and given a thread, the thread
 * that runs one command at a time on the key, and the end of a key that left
 * (unlisted, or its node hung up: a key plugged in again under the same name
 * is a new one).
 *
 * The reports of a key are read and written by its thread only, through
 * sk_io_read and sk_io_write: they look for a stop every SK_SLICE_MS, send
 * CTAPHID_CANCEL once to a CTAP2 key, give it SK_CANCEL_MS to answer, and
 * then give up the channel (the next command takes a new one, so a late
 * answer is never read as the next command's).
 */

#include "userland/desktop/wayland/backend/security-key/security-key-private.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <string.h>

static void sk_key_open(struct kl_backend_security_key *operation, const struct pk_os_device *device);
static struct sk_key *sk_key_find(struct kl_backend_security_key *operation, const char *path);
static int sk_key_hung_up(const struct sk_key *key);
static int sk_key_thread_start(struct sk_key *key);
static void sk_key_join(struct sk_key *key);
static void *sk_key_main(void *argument);
static int sk_io_write(void *context, const uint8_t *report, size_t size);
static int sk_io_read(void *context, uint8_t *report, size_t size, unsigned timeout_ms);

/*
 * Lists the keys: those that left are let go, and each new node is opened.
 */
void
sk_keys_scan(
	struct kl_backend_security_key *operation)
{
	struct pk_os_device devices[PK_OS_DEVICES_MAX];
	struct sk_key *key;
	size_t count;
	size_t index;
	size_t listed;
	int compared;
	int hung_up;
	int error;

	/* The nodes that are keys now; a listing that failed leaves what is known. */
	count = 0U;
	error = pk_os_list(devices, PK_OS_DEVICES_MAX, &count);
	if (error != 0)
		return;

	/* A key held whose node is no longer listed has left. */
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		key = &operation->keys[index];
		if (!key->used || key->leaving)
			continue;
		for (listed = 0U;
		     listed < count;
		     listed++) {
			compared = strcmp(devices[listed].path, key->path);
			if (compared == 0)
				break;
		}
		hung_up = sk_key_hung_up(key);
		if (listed == count || hung_up)
			sk_key_leave(key);
	}

	/* Each node not held yet is opened; a node another program holds is counted. */
	operation->listing.listed = count;
	operation->listing.busy = 0U;
	operation->listing.blocked = 0U;
	for (listed = 0U;
	     listed < count;
	     listed++) {
		key = sk_key_find(operation, devices[listed].path);
		if (key != NULL)
			continue;
		sk_key_open(operation, &devices[listed]);
	}

	/* With no key open, whether one is kept from the compositor for want of permission. */
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		key = &operation->keys[index];
		if (key->used && !key->leaving)
			return;
	}
	error = pk_os_blocked(&operation->listing.blocked);
	if (error != 0)
		operation->listing.blocked = 0U;
}

/*
 * Frees the slots of the keys that left, once their threads have ended.
 */
void
sk_keys_reap(
	struct kl_backend_security_key *operation)
{
	struct sk_key *key;
	size_t index;
	int exited;

	/* Each key that is leaving; a thread stuck in a write is waited for later. */
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		key = &operation->keys[index];
		if (!key->used || !key->leaving)
			continue;
		(void)pthread_mutex_lock(&operation->lock);

		exited = key->exited;

		(void)pthread_mutex_unlock(&operation->lock);
		if (exited)
			sk_key_join(key);
	}
}

/*
 * Ends every key's thread and waits for it: the nodes are closed and the slots free.
 */
void
sk_keys_end(
	struct kl_backend_security_key *operation)
{
	struct sk_key *key;
	size_t index;

	/* Every thread is told first, so that the cancels go out together. */
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		key = &operation->keys[index];
		if (key->used && !key->leaving)
			sk_key_leave(key);
	}

	/* Then each is waited for. */
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		key = &operation->keys[index];
		if (key->used)
			sk_key_join(key);
	}
}

/*
 * Gives an idle key's thread its next command.
 */
void
sk_key_issue(
	struct sk_key *key,
	enum sk_command command)
{
	struct kl_backend_security_key *operation;

	/* The mailbox under the lock. */
	operation = key->operation;
	(void)pthread_mutex_lock(&operation->lock);

	key->command = command;
	key->busy = 1;
	key->done = 0;
	key->stop = 0;
	sk_signal_locked(operation);

	(void)pthread_mutex_unlock(&operation->lock);
	key->issued = command;
	key->retry_ms = 0U;
}

/*
 * Has the key's last command given again after a rest (the worker calls
 * sk_key_retry at its turns).
 */
void
sk_key_later(
	struct sk_key *key)
{
	uint64_t now;

	/* A rest, so a key that keeps failing does not spin. */
	now = sk_now_ms();
	key->retry_ms = now + SK_BUSY_MS;
}

/*
 * Notes that the key's channel was busy, and has the command given again after a rest.
 */
void
sk_key_busy(
	struct sk_key *key)
{
	uint64_t now;

	/* A new stretch of busy answers, or one more of this one. */
	now = sk_now_ms();
	if (key->busy_ms == 0U || now >= key->busy_ms + SK_BUSY_GAP_MS)
		key->busy_since_ms = now;
	key->busy_ms = now;

	/* Tried again after a rest. */
	sk_key_later(key);
}

/*
 * Gives a command that rested when its time has come: 1 while the command
 * is resting (or was just given again), so its old answer is not looked at.
 */
int
sk_key_retry(
	struct sk_key *key)
{
	uint64_t now;

	/* Nothing to give again. */
	if (key->retry_ms == 0U)
		return 0;
	now = sk_now_ms();
	if (now >= key->retry_ms)
		sk_key_issue(key, key->issued);

	/* Succeeded: resting or given. */
	return 1;
}

/*
 * Tells whether the key's last command has ended; its answer may then be read.
 * An end other than busy ends the stretch of busy answers.
 */
int
sk_key_done(
	struct sk_key *key)
{
	struct kl_backend_security_key *operation;
	int done;

	/* The mailbox under the lock. */
	operation = key->operation;
	(void)pthread_mutex_lock(&operation->lock);

	done = 0;
	if (key->done && !key->busy)
		done = 1;

	(void)pthread_mutex_unlock(&operation->lock);

	/* The key answered something else than busy. */
	if (done && key->error != EBUSY)
		key->busy_ms = 0U;

	/* Succeeded: whether. */
	return done;
}

/*
 * Tells whether the key has no command waiting or running.
 */
int
sk_key_idle(
	struct sk_key *key)
{
	struct kl_backend_security_key *operation;
	int idle;

	/* The mailbox under the lock. */
	operation = key->operation;
	(void)pthread_mutex_lock(&operation->lock);

	idle = 1;
	if (key->busy)
		idle = 0;

	(void)pthread_mutex_unlock(&operation->lock);

	/* Succeeded: whether. */
	return idle;
}

/*
 * Stops the key's command under way (CANCEL, then the channel given up), and
 * gives no resting command again.
 */
void
sk_key_stop(
	struct sk_key *key)
{
	struct kl_backend_security_key *operation;

	/* The flag the key's reads look at. */
	operation = key->operation;
	(void)pthread_mutex_lock(&operation->lock);

	key->stop = 1;

	(void)pthread_mutex_unlock(&operation->lock);
	key->retry_ms = 0U;
}

/*
 * Lets a key go: its command is stopped and its thread told to end.
 */
void
sk_key_leave(
	struct sk_key *key)
{
	struct kl_backend_security_key *operation;

	/* The stop, and the last command. */
	operation = key->operation;
	(void)pthread_mutex_lock(&operation->lock);

	key->stop = 1;
	key->command = SK_QUIT;
	sk_signal_locked(operation);

	(void)pthread_mutex_unlock(&operation->lock);
	key->leaving = 1;
}

/*
 * Tells whether the key's command has to stop: this key is stopped, the operation cancelled, or its time over.
 */
int
sk_key_stopped(
	struct sk_key *key)
{
	struct kl_backend_security_key *operation;
	uint64_t now;
	int stopped;

	/* The flags under the lock; the deadline never changes. */
	operation = key->operation;
	now = sk_now_ms();
	(void)pthread_mutex_lock(&operation->lock);

	stopped = 0;
	if (key->stop || operation->cancelled || now >= operation->deadline_ms)
		stopped = 1;

	(void)pthread_mutex_unlock(&operation->lock);

	/* Succeeded: whether. */
	return stopped;
}

/* Tells whether a held node hung up (its device left, even when another took its name). */
static int
sk_key_hung_up(
	const struct sk_key *key)
{
	struct pollfd node;
	int ready;

	/* The node's state without waiting. */
	node.fd = key->poll_fd;
	node.events = 0;
	node.revents = 0;
	ready = poll(&node, 1, 0);
	if (ready <= 0)
		return 0;

	/* Succeeded: whether it hung up. */
	if ((node.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0)
		return 1;
	return 0;
}

/* Finds the slot that holds a node (not one leaving), or NULL. */
static struct sk_key *
sk_key_find(
	struct kl_backend_security_key *operation,
	const char *path)
{
	struct sk_key *key;
	size_t index;
	int compared;

	/* Each slot with a node. */
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		key = &operation->keys[index];
		if (!key->used || key->leaving)
			continue;
		compared = strcmp(key->path, path);
		if (compared == 0)
			return key;
	}

	/* Succeeded: none holds it. */
	return NULL;
}

/* Opens a node into a free slot, starts the key's thread, and has it identify the key. */
static void
sk_key_open(
	struct kl_backend_security_key *operation,
	const struct pk_os_device *device)
{
	struct sk_key *key;
	size_t index;
	int error;

	/* A free slot. */
	key = NULL;
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		if (!operation->keys[index].used) {
			key = &operation->keys[index];
			break;
		}
	}
	if (key == NULL)
		return;

	/* The node, taken for this operation alone where the system can; one that does not open is tried at the next listing. */
	memset(key, 0, sizeof(*key));
	key->operation = operation;
	key->index = (unsigned)index;
	key->handle.descriptor = -1;
	memcpy(key->path, device->path, sizeof(key->path));
	error = sk_node_opening(operation);
	if (error != 0)
		return;
	error = pk_os_open(&key->handle, device->path, 1, &key->node);
	if (error != 0) {
		sk_node_closed(operation);
		if (error == EBUSY)
			operation->listing.busy++;
		return;
	}

	/* The key's thread. */
	key->poll_fd = key->handle.descriptor;
	key->used = 1;
	error = sk_key_thread_start(key);
	if (error != 0) {
		pk_os_close(&key->handle);
		sk_node_closed(operation);
		key->used = 0;
		return;
	}

	/* Its channel and what it is. */
	key->stage = SK_STAGE_IDENTIFY;
	sk_key_issue(key, SK_IDENTIFY);
}

/* Starts a key's thread, one the worker joins: 0 or an errno value. */
static int
sk_key_thread_start(
	struct sk_key *key)
{
	const struct kl_backend_threads *threads;
	sigset_t all;
	sigset_t previous;
	int error;

	/* Lent by the compositor. */
	threads = &key->operation->threads;
	if (threads->start != NULL) {
		error = threads->start("key-io", sk_key_main, key, &key->thread);
		return error;
	}

	/* Without it, a thread of its own, with every signal blocked. */
	(void)sigfillset(&all);
	(void)pthread_sigmask(SIG_SETMASK, &all, &previous);
	error = pthread_create(&key->thread, NULL, sk_key_main, key);
	(void)pthread_sigmask(SIG_SETMASK, &previous, NULL);

	/* Succeeded or not: the errno value. */
	return error;
}

/* Waits for a key's thread, forgets what it found, wipes its token, and frees the slot. */
static void
sk_key_join(
	struct sk_key *key)
{
	struct kl_backend_security_key *operation;
	struct sk_secret *secret;

	/* The thread; the compositor's register forgets it after the join. */
	operation = key->operation;
	(void)pthread_join(key->thread, NULL);
	if (operation->threads.start != NULL && operation->threads.ended != NULL)
		operation->threads.ended("key-io");

	/* A PIN it was to read and never did is wiped. */
	(void)pthread_mutex_lock(&operation->lock);

	if (operation->pin_user == key->index + 1U) {
		pk_crypto_wipe(operation->secret->pin, sizeof(operation->secret->pin));
		operation->pin_user = 0U;
	}

	(void)pthread_mutex_unlock(&operation->lock);

	/* The answers it left, and its PIN token. */
	sk_command_forget(key);
	secret = operation->secret;
	pk_crypto_wipe(secret->token[key->index], sizeof(secret->token[key->index]));
	secret->token_size[key->index] = 0U;
	key->used = 0;
}

/* A key's thread: one command at a time, until told to end or the operation is cancelled. */
static void *
sk_key_main(
	void *argument)
{
	struct sk_key *key;
	struct kl_backend_security_key *operation;
	enum sk_command command;
	unsigned failure;
	uint8_t status;
	int error;

	/* The key this thread talks to. */
	key = argument;
	operation = key->operation;
	(void)pthread_mutex_lock(&operation->lock);

	for (;;) {
		/* The next command. */
		while (key->command == 0 && !operation->cancelled)
			(void)pthread_cond_wait(&operation->wake, &operation->lock);
		if (operation->cancelled || key->command == SK_QUIT)
			break;
		command = key->command;
		key->command = 0;

		(void)pthread_mutex_unlock(&operation->lock);

		/* Run without the lock, so the event loop and the other keys go on. */
		key->stop_ms = 0U;
		error = sk_command_run(key, command);
		failure = pk_ctap2_failure(&key->device, error);
		status = key->device.last_status;

		(void)pthread_mutex_lock(&operation->lock);

		key->error = error;
		key->failure = failure;
		key->status = status;
		key->busy = 0;
		key->done = 1;
		sk_signal_locked(operation);
	}

	(void)pthread_mutex_unlock(&operation->lock);

	/* The node, and with it the grab. */
	pk_os_close(&key->handle);
	sk_node_closed(operation);

	/* The slot may be freed. */
	(void)pthread_mutex_lock(&operation->lock);

	key->busy = 0;
	key->exited = 1;
	sk_signal_locked(operation);

	(void)pthread_mutex_unlock(&operation->lock);

	/* Succeeded: ended. */
	return NULL;
}

/* Writes a report, unless the command is stopped (CANCEL itself goes through). */
static int
sk_io_write(
	void *context,
	const uint8_t *report,
	size_t size)
{
	struct sk_key *key;
	int stopped;
	int error;

	/* A stopped command sends nothing more; the key drops a message that does not go on. */
	key = context;
	stopped = sk_key_stopped(key);
	if (stopped && report[5] != PK_HID_CANCEL) {
		key->resync = 1;
		return ECANCELED;
	}

	/* Succeeded or not: the node's write, which tells a node gone. */
	error = key->node.write(key->node.context, report, size);
	if (error == ENODEV || error == EIO)
		key->lost = 1;
	return error;
}

/* Reads a report, looking for a stop every slice. */
static int
sk_io_read(
	void *context,
	uint8_t *report,
	size_t size,
	unsigned timeout_ms)
{
	struct sk_key *key;
	uint64_t deadline;
	uint64_t now;
	uint64_t left;
	uint64_t cancel_left;
	int stopped;
	int error;

	/* Until a report, the time, or a stop. */
	key = context;
	now = sk_now_ms();
	deadline = now + timeout_ms;
	for (;;) {
		stopped = sk_key_stopped(key);
		now = sk_now_ms();
		if (stopped && key->stop_ms == 0U) {
			/* No channel yet, or a key of U2F, which has nothing to cancel: given up at once. */
			if (key->hid.channel == 0U || !key->ctap2) {
				key->resync = 1;
				return ECANCELED;
			}
			(void)pk_hid_cancel(&key->hid);
			key->stop_ms = now;
		}

		/* The time of the read, and of the answer to CANCEL. */
		if (stopped && now >= key->stop_ms + SK_CANCEL_MS) {
			key->resync = 1;
			return ECANCELED;
		}
		if (now >= deadline)
			return ETIMEDOUT;
		left = deadline - now;
		if (left > SK_SLICE_MS)
			left = SK_SLICE_MS;
		if (stopped) {
			cancel_left = key->stop_ms + SK_CANCEL_MS - now;
			if (left > cancel_left)
				left = cancel_left;
		}

		/* One slice; after a cancel, the key's answer goes up as any other. */
		error = key->node.read(key->node.context, report, size, (unsigned)left);
		if (error == ENODEV || error == EIO)
			key->lost = 1;
		if (error != ETIMEDOUT)
			return error;
	}
}

/*
 * Gives the key's reports through the reads and writes that stop, to the channel pk_hid_open takes.
 */
void
sk_key_io(
	struct sk_key *key,
	struct pk_hid_io *io)
{
	/* The wrapped pair. */
	io->context = key;
	io->write = sk_io_write;
	io->read = sk_io_read;
}

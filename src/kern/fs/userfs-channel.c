/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Character device, request dispatch, killable wait loop and teardown for
 * userfs daemon channels.
 */

#include <hal/hal.h>
#include <kern/atomic.h>
#include <kern/cdev.h>
#include <kern/clock.h>
#include <kern/file.h>
#include <kern/filedesc.h>
#include <kern/kcrt.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/mount.h>
#include <kern/poll.h>
#include <kern/process.h>
#include <kern/signal.h>
#include <kern/thread.h>
#include <kern/uaccess.h>
#include <kern/waitq.h>
#include <stddef.h>
#include <stdint.h>
#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/poll.h>
#include <uapi/types.h>
#include <uapi/userfs.h>

#include "kern/fs/userfs-check.h"
#include "kern/fs/userfs-internal.h"
#include "kern/fs/userfs-queue.h"

/* Device minor identity and request timeout bounds in milliseconds. */
#define USERFS_CDEV_NUMBER		0x0001000bU
#define USERFS_WAIT_SLICE_MS		250ULL
#define USERFS_REQUEST_TIMEOUT_MS	30000ULL
#define USERFS_SYNC_TIMEOUT_MS		60000ULL

/* Per-open /dev/userfs channel binding to a mounted connection generation. */
struct userfs_channel {
	struct spinlock lock;
	struct userfs_connection *conn;
	uint64_t generation;
	unsigned mounting;
};

static int userfs_channel_open(struct file *file);
static int userfs_channel_close(struct file *file);
static int userfs_channel_ioctl(struct file *file, unsigned long request, uintptr_t argument);
static int userfs_channel_poll(struct file *file, short requested, short *returned);
static const void *userfs_channel_async_key(struct file *file);
static int userfs_ioctl_receive(struct file *file, uintptr_t argument);
static int userfs_ioctl_reply(struct file *file, uintptr_t argument);
static int userfs_ioctl_fill(struct file *file, uintptr_t argument);
static int userfs_room_ready(void *context, int *error);
static int userfs_enqueue(struct userfs_connection *connection, struct userfs_pending *pending);
static int userfs_call_common(struct userfs_connection *connection, const struct userfs_request *request, const char *name, const char *name2, const struct userfs_late *late, struct userfs_result *result, int *kept);
static int userfs_request_done(void *context, int *error);
static int userfs_validate_request_name(const char *name, size_t *length_out);
static int userfs_build_request_body(const struct userfs_request *request, const char *name, const char *name2, void **body_out, uint32_t *size_out);
static void userfs_cleanup_retired_list(struct userfs_connection *conn, struct userfs_event *list, int error);
static void userfs_cleanup_abandoned_pending(struct userfs_connection *conn, struct userfs_pending *pending, int error, struct file *reply_file);
static void userfs_connection_gone_locked(struct userfs_connection *conn, struct userfs_event **cleanup_out);

/* Character device operations published on /dev/userfs. */
static const struct cdev_ops userfs_cdev_ops = {
	.open = userfs_channel_open,
	.close = userfs_channel_close,
	.ioctl = userfs_channel_ioctl,
	.poll = userfs_channel_poll,
	.async_key = userfs_channel_async_key,
};

/*
 * Registers the userfs filesystem type and /dev/userfs character device.
 */
int
userfs_init(
	void)
{
	int error;

	/* Initializes mount serialization and list tracking locks before registration. */
	error = userfs_mount_init();
	if (error != 0)
		return error;

	/* Initializes the list of the local files in use. */
	userfs_file_init();

	/* Registers the external filesystem type before publishing its device node. */
	error = filesystem_register(&userfs_fs_type);
	if (error != 0)
		return error;

	/* Publishes /dev/userfs for daemon control opens. */
	error = cdev_register("userfs", (dev_t)USERFS_CDEV_NUMBER, &userfs_cdev_ops, NULL);
	if (error != 0)
		return error;

	/* Succeeded: userfs is registered. */
	return 0;
}

/*
 * Reserves an unmounted channel so concurrent USERFS_IOC_MOUNT calls serialize.
 */
int
userfs_channel_begin_mount(
	struct file *file)
{
	struct userfs_channel *channel;
	unsigned long irq;
	int busy;

	/* Refuses a missing file or uninitialized channel. */
	if (file == NULL)
		return ENXIO;
	channel = cdev_file_private(file);
	if (channel == NULL)
		return ENXIO;

	/* Marks mounting only when the channel is idle and unmounted. */
	busy = 0;
	irq = spin_lock_irqsave(&channel->lock);

	if (channel->conn != NULL || channel->mounting != 0U)
		busy = 1;
	else
		channel->mounting = 1U;

	spin_unlock_irqrestore(&channel->lock, irq);

	if (busy != 0)
		return EBUSY;

	/* Succeeded: this caller owns the channel mount transition. */
	return 0;
}

/*
 * Completes or cancels a channel mount transition by updating conn and generation.
 */
void
userfs_channel_finish_mount(
	struct file *file,
	struct userfs_connection *connection,
	uint64_t generation)
{
	struct userfs_channel *channel;
	unsigned long irq;

	/* Ignores a missing file or uninitialized channel. */
	if (file == NULL)
		return;
	channel = cdev_file_private(file);
	if (channel == NULL)
		return;

	/* Records the mounted connection and generation, or clears mounting on rollback. */
	irq = spin_lock_irqsave(&channel->lock);

	channel->conn = connection;
	channel->generation = generation;
	channel->mounting = 0U;

	spin_unlock_irqrestore(&channel->lock, irq);
}

/*
 * Marks connection GONE if generation still matches conn->channel_generation.
 *
 * Returns 1 when this call transitioned the matching generation to GONE, or 0
 * when the connection was already superseded or GONE.
 */
int
userfs_connection_gone_generation(
	struct userfs_connection *connection,
	uint64_t generation)
{
	struct userfs_event *cleanup_head;
	unsigned long irq;
	int owner;

	/* Ignores a missing connection pointer. */
	if (connection == NULL)
		return 0;

	/* Marks GONE and drains the queue only if generation still matches. */
	cleanup_head = NULL;
	owner = 0;
	irq = spin_lock_irqsave(&connection->lock);

	if (generation == connection->channel_generation &&
	    connection->state != USERFS_CONNECTION_GONE) {
		owner = 1;
		userfs_connection_gone_locked(connection, &cleanup_head);
	}

	spin_unlock_irqrestore(&connection->lock, irq);

	/* Finishes drained notices and abandoned headers outside connection->lock. */
	userfs_cleanup_retired_list(connection, cleanup_head, EIO);

	/* Reports whether this generation owned the transition. */
	return owner;
}

/*
 * Allocates and initializes a new live userfs connection object.
 *
 * The caller receives one reference, and channel_generation starts at 1.
 */
int
userfs_connection_create(
	uid_t owner_uid,
	gid_t owner_gid,
	unsigned flags,
	struct userfs_connection **result)
{
	struct userfs_connection *conn;
	struct thread *thread;
	struct process *proc;
	int error;

	/* Refuses a missing output pointer. */
	if (result == NULL)
		return EINVAL;
	*result = NULL;

	/* Allocates zeroed storage for the connection and its embedded queue. */
	conn = kern_calloc(1U, sizeof(*conn));
	if (conn == NULL)
		return ENOMEM;

	/* Initializes the node lookup mutex before publishing any reference. */
	error = mutex_init(&conn->node_lock, LOCK_RANK_USERFS_NODE, "userfs node");
	if (error != 0) {
		kern_free(conn);
		return error;
	}

	/* Initializes spinlock, reference count, wait queues and fixed mount identity. */
	refcount_init(&conn->refs, 1U);
	spin_init(&conn->lock, LOCK_RANK_USERFS_STATE, "userfs connection");
	conn->state = USERFS_CONNECTION_LIVE;
	conn->channel_generation = 1ULL;
	userfs_queue_init(&conn->queue);
	waitq_init(&conn->arrival, "userfs arrival");
	waitq_init(&conn->room, "userfs room");
	conn->next_content = 1ULL;
	conn->owner_uid = owner_uid;
	conn->owner_gid = owner_gid;
	conn->flags = flags;

	/* Records the creating process identity for daemon self-wait detection. */
	thread = curthread;
	proc = NULL;
	if (thread != NULL)
		proc = thread->proc;
	if (proc != NULL) {
		conn->daemon = proc;
		conn->daemon_generation = proc->generation;
	}

	*result = conn;

	/* Succeeded: caller holds the initial reference to the live connection. */
	return 0;
}

/*
 * Retains an additional reference on a userfs connection.
 */
void
userfs_connection_ref(
	struct userfs_connection *connection)
{
	/* Ignores a missing connection pointer. */
	if (connection != NULL)
		refcount_get(&connection->refs);
}

/*
 * Releases a reference on a userfs connection and frees it when none remain.
 */
void
userfs_connection_release(
	struct userfs_connection *connection)
{
	int last;

	/* Ignores a missing connection pointer. */
	if (connection == NULL)
		return;

	/* Frees the connection storage once the final reference drops. */
	last = refcount_put(&connection->refs);
	if (last != 0)
		kern_free(connection);
}

/*
 * Blocks the calling thread in 250 ms killable slices until a predicate holds,
 * a fatal or terminating signal arrives, or the timeout expires.
 *
 * The caller holds no lock on entry; condition_lock is acquired with
 * spin_lock_irqsave() around predicate evaluation and waitq_sleep(), and is
 * always released before checking signal_fatal_pending() or
 * signal_terminating_pending().
 */
int
userfs_wait(
	struct userfs_waiting *waiting)
{
	struct thread *thread;
	uint64_t deadline;
	uint64_t now_ticks;
	uint64_t timeout_ticks;
	uint64_t slice_ticks;
	uint64_t slice_deadline;
	uint64_t observed;
	unsigned long irq;
	enum signal_fatal fatal;
	int terminating;
	int has_deadline;
	int done_error;
	int finished;
	int sleep_error;

	/* Rejects an incomplete wait descriptor. */
	if (waiting == NULL ||
	    waiting->condition_lock == NULL ||
	    waiting->waitq == NULL ||
	    waiting->done == NULL)
		return EINVAL;

	/* Refuses any daemon wait while holding the shared namespace transaction gate. */
	if (mount_namespace_gate_owned() != 0)
		HAL_FATAL("userfs_wait called while holding namespace transaction gate");

	/* Computes the absolute tick deadline when a finite timeout is requested. */
	has_deadline = 0;
	deadline = 0ULL;
	if (waiting->timeout_ms != 0ULL) {
		has_deadline = 1;
		now_ticks = clock_ticks_ceil();
		timeout_ticks = kern_ms_to_ticks(waiting->timeout_ms);
		if (timeout_ticks > UINT64_MAX - now_ticks)
			deadline = UINT64_MAX;
		else
			deadline = now_ticks + timeout_ticks;
	}

	/* Loops in bounded slices so terminating signals wake within 250 ms. */
	for (;;) {
		/* Checks fatal and terminating signals with no spinlock held. */
		thread = curthread;
		if (thread != NULL) {
			fatal = signal_fatal_pending(thread);
			terminating = signal_terminating_pending(thread);
			if (fatal != SIGNAL_FATAL_NONE || terminating != 0)
				return EINTR;
		}

		/* Evaluates completion, deadline and next 250 ms sleep slice under condition_lock. */
		irq = spin_lock_irqsave(waiting->condition_lock);

		done_error = 0;
		finished = waiting->done(waiting->context, &done_error);
		if (finished != 0) {
			spin_unlock_irqrestore(waiting->condition_lock, irq);
			return done_error;
		}

		now_ticks = clock_ticks();
		if (has_deadline != 0 && now_ticks >= deadline) {
			spin_unlock_irqrestore(waiting->condition_lock, irq);
			return ETIMEDOUT;
		}

		slice_ticks = kern_ms_to_ticks(USERFS_WAIT_SLICE_MS);
		if (slice_ticks > UINT64_MAX - now_ticks)
			slice_deadline = UINT64_MAX;
		else
			slice_deadline = now_ticks + slice_ticks;
		if (has_deadline != 0 && slice_deadline > deadline)
			slice_deadline = deadline;

		observed = waitq_sequence(waiting->waitq);
		sleep_error = waitq_sleep(waiting->waitq,
					  waiting->condition_lock,
					  observed,
					  slice_deadline,
					  WAITQ_KILLABLE);

		spin_unlock_irqrestore(waiting->condition_lock, irq);

		/* Stops immediately when waitq_sleep reports a fatal interruption. */
		if (sleep_error == EINTR)
			return EINTR;
	}
}

/*
 * Tells whether the calling thread may wait for the daemon: EACCES under an
 * external-wait guard, EDEADLK for the daemon itself, 0 otherwise.
 */
int
userfs_may_wait(
	struct userfs_connection *connection)
{
	struct thread *thread;
	struct process *caller;
	unsigned long irq;
	int is_daemon;

	/* Refuses daemon waits while the thread holds an external-wait guard. */
	thread = curthread;
	if (thread != NULL && thread->external_wait_refused != 0U)
		return EACCES;

	/* Refuses synchronous calls from the daemon process serving this mount. */
	caller = NULL;
	if (thread != NULL)
		caller = thread->proc;

	irq = spin_lock_irqsave(&connection->lock);

	is_daemon = 0;
	if (caller != NULL &&
	    caller == connection->daemon &&
	    caller->generation == connection->daemon_generation)
		is_daemon = 1;

	spin_unlock_irqrestore(&connection->lock, irq);

	if (is_daemon != 0)
		return EDEADLK;

	/* Succeeded: this thread may wait. */
	return 0;
}

/*
 * Sends one request to the daemon and waits for its reply, timeout, signal
 * or connection teardown.
 *
 * Caller holds no VFS or userfs locks.
 */
int
userfs_call(
	struct userfs_connection *connection,
	const struct userfs_request *request,
	const char *name,
	const char *name2,
	struct userfs_result *result)
{
	int kept;
	int error;

	/* Nothing is left behind for a request that only answers its caller. */
	error = userfs_call_common(connection, request, name, name2, NULL, result, &kept);

	/* Reports the outcome of the request. */
	return error;
}

/*
 * Sends a request whose late answer must still be seen to, as an OPEN's must.
 *
 * *kept is set to 1 when the caller gave up after the daemon had the request:
 * the request then owns everything late names, and the caller must not touch
 * any of it.  Otherwise the caller keeps it all.  Caller holds no lock.
 */
int
userfs_call_late(
	struct userfs_connection *connection,
	const struct userfs_request *request,
	const struct userfs_late *late,
	struct userfs_result *result,
	int *kept)
{
	int error;

	/* Refuses missing parameters. */
	if (late == NULL || kept == NULL)
		return EINVAL;

	/* Reports the outcome of the request. */
	error = userfs_call_common(connection, request, NULL, NULL, late, result, kept);
	return error;
}

/* The body of userfs_call() and userfs_call_late(). */
static int
userfs_call_common(
	struct userfs_connection *connection,
	const struct userfs_request *request,
	const char *name,
	const char *name2,
	const struct userfs_late *late,
	struct userfs_result *result,
	int *kept)
{
	struct userfs_pending *pending;
	struct userfs_waiting waiting;
	void *body;
	void *free_body;
	uint32_t body_size;
	uint64_t room_deadline;
	uint64_t now_ticks;
	uint64_t rem_ticks;
	uint64_t rem_ms;
	unsigned long irq;
	int error;
	int put_error;
	int wait_error;
	int abandon_rc;
	int reply_error;

	/* Refuses missing mandatory parameters. */
	if (connection == NULL || request == NULL || result == NULL || kept == NULL)
		return EINVAL;

	/* Clears the outputs before any fallible step. */
	kern_memset(result, 0, sizeof(*result));
	*kept = 0;

	/* Refuses the daemon and a thread that must not wait. */
	error = userfs_may_wait(connection);
	if (error != 0)
		return error;

	/* Allocates and serializes the request message body before queuing. */
	body = NULL;
	body_size = 0U;
	error = userfs_build_request_body(request, name, name2, &body, &body_size);
	if (error != 0)
		return error;

	/* Allocates the queue header separately so an abandoned body frees early. */
	pending = kern_calloc(1U, sizeof(*pending));
	if (pending == NULL) {
		kern_free(body);
		return ENOMEM;
	}

	/* Initializes the request header before it can become visible on the queue. */
	waitq_init(&pending->waitq, "userfs req");
	pending->kind = request->kind;
	pending->body_size = body_size;
	pending->body = body;
	if (request->kind == USERFS_SYNC)
		pending->timeout_ms = USERFS_SYNC_TIMEOUT_MS;
	else
		pending->timeout_ms = USERFS_REQUEST_TIMEOUT_MS;

	/* What a late answer needs is set before anything can see the request. */
	if (late != NULL) {
		pending->late_open = late->open;
		pending->late_release = late->release;
		pending->late_context = late->context;
		pending->late_has_content = late->has_content;
	}

	/* Computes an overall 30-second deadline for waiting on queue capacity. */
	now_ticks = clock_ticks_ceil();
	rem_ticks = kern_ms_to_ticks(USERFS_REQUEST_TIMEOUT_MS);
	if (rem_ticks > UINT64_MAX - now_ticks)
		room_deadline = UINT64_MAX;
	else
		room_deadline = now_ticks + rem_ticks;

	/* Waits for room if needed, verifies liveness and freshness, and enqueues once. */
	for (;;) {
		put_error = userfs_enqueue(connection, pending);
		if (put_error == 0)
			break;

		/* Stops on unexpected enqueue failure other than full queue. */
		if (put_error != EAGAIN) {
			kern_free(body);
			kern_free(pending);
			return put_error;
		}

		/* Enforces the total 30-second budget across room wait retries. */
		now_ticks = clock_ticks();
		if (now_ticks >= room_deadline) {
			kern_free(body);
			kern_free(pending);
			return ETIMEDOUT;
		}

		rem_ms = kern_ticks_to_ms(room_deadline - now_ticks);
		if (rem_ms == 0ULL)
			rem_ms = 1ULL;

		waiting.condition_lock = &connection->lock;
		waiting.waitq = &connection->room;
		waiting.done = userfs_room_ready;
		waiting.context = connection;
		waiting.timeout_ms = rem_ms;
		wait_error = userfs_wait(&waiting);
		if (wait_error != 0) {
			kern_free(body);
			kern_free(pending);
			return wait_error;
		}
	}

	/* Waits for REPLY or connection teardown on this request's own wait queue. */
	waiting.condition_lock = &connection->lock;
	waiting.waitq = &pending->waitq;
	waiting.done = userfs_request_done;
	waiting.context = pending;
	waiting.timeout_ms = pending->timeout_ms;
	wait_error = userfs_wait(&waiting);

	/* Consumes a completed reply or abandons the request according to its state. */
	irq = spin_lock_irqsave(&connection->lock);

	abandon_rc = userfs_queue_abandon(&connection->queue, &pending->event);
	if (abandon_rc == 2) {
		/* Reply or drain already completed this request; consume its outcome. */
		*result = pending->result;
		reply_error = pending->event.error;
		free_body = pending->body;
		pending->body = NULL;

		spin_unlock_irqrestore(&connection->lock, irq);

		if (free_body != NULL)
			kern_free(free_body);
		kern_free(pending);
		return reply_error;
	}

	if (abandon_rc == 1) {
		/* Detached from waiting before delivery; free header and body after waking room. */
		waitq_wake_all(&connection->room);
		free_body = pending->body;
		pending->body = NULL;

		spin_unlock_irqrestore(&connection->lock, irq);

		if (free_body != NULL)
			kern_free(free_body);
		kern_free(pending);
		return wait_error;
	}

	if (pending->event.state == USERFS_EVENT_COPYING) {
		/* RECEIVE copyout is still reading body; finish_take or untake owns cleanup. */
		*kept = 1;
		spin_unlock_irqrestore(&connection->lock, irq);
		return wait_error;
	}

	/* Request transitioned DELIVERED -> ABANDONED: free body now and leave header queued. */
	*kept = 1;
	free_body = pending->body;
	pending->body = NULL;

	spin_unlock_irqrestore(&connection->lock, irq);

	if (free_body != NULL)
		kern_free(free_body);

	/* Reports the signal or timeout that ended the caller's wait. */
	return wait_error;
}

/*
 * Puts one request on the queue: EIO when the mount is over, ETIMEDOUT when
 * the daemon takes nothing, EAGAIN when 256 requests are unfinished.
 */
static int
userfs_enqueue(
	struct userfs_connection *connection,
	struct userfs_pending *pending)
{
	struct userfs_request *wire;
	uint64_t now_ms;
	uint64_t oldest_ms;
	unsigned long irq;
	int error;

	/* Enqueues under connection->lock when state is LIVE and queue is healthy. */
	irq = spin_lock_irqsave(&connection->lock);

	if (connection->state != USERFS_CONNECTION_LIVE) {
		spin_unlock_irqrestore(&connection->lock, irq);
		return EIO;
	}

	now_ms = clock_milliseconds(NULL);
	oldest_ms = userfs_queue_oldest(&connection->queue);
	if (oldest_ms != UINT64_MAX &&
	    now_ms > oldest_ms &&
	    (now_ms - oldest_ms) > USERFS_REQUEST_TIMEOUT_MS) {
		spin_unlock_irqrestore(&connection->lock, irq);
		return ETIMEDOUT;
	}

	error = userfs_queue_put_request(&connection->queue, &pending->event, now_ms);
	if (error == 0) {
		wire = (struct userfs_request *)pending->body;
		wire->id = pending->event.id;
		pending->result.sequence = connection->change_sequence;
		waitq_wake_all(&connection->arrival);
		poll_notify_object(connection);
	}

	spin_unlock_irqrestore(&connection->lock, irq);

	/* Reports 0 once the daemon can take it. */
	return error;
}

/*
 * Waits until a request can be queued, for a caller that may not put one
 * before it is ready to.
 */
int
userfs_wait_room(
	struct userfs_connection *connection)
{
	struct userfs_waiting waiting;
	int error;

	waiting.condition_lock = &connection->lock;
	waiting.waitq = &connection->room;
	waiting.done = userfs_room_ready;
	waiting.context = connection;
	waiting.timeout_ms = USERFS_REQUEST_TIMEOUT_MS;
	error = userfs_wait(&waiting);

	/* Reports 0 once fewer than 256 requests are unfinished. */
	return error;
}

/*
 * Queues a request nobody waits for: late_open is called, outside the
 * connection's lock, when it is answered or dropped.  Never sleeps; EAGAIN
 * when the queue is full.  On an error late_open is not called.
 */
int
userfs_send_detached(
	struct userfs_connection *connection,
	const struct userfs_request *request,
	const struct userfs_late *late)
{
	struct userfs_pending *pending;
	void *body;
	uint32_t body_size;
	int error;

	/* Refuses a request without somebody to tell. */
	if (connection == NULL || request == NULL || late == NULL || late->open == NULL)
		return EINVAL;

	/* Builds the message and its header, which the queue then owns. */
	body = NULL;
	body_size = 0U;
	error = userfs_build_request_body(request, NULL, NULL, &body, &body_size);
	if (error != 0)
		return error;

	pending = kern_calloc(1U, sizeof(*pending));
	if (pending == NULL) {
		kern_free(body);
		return ENOMEM;
	}

	waitq_init(&pending->waitq, "userfs req");
	pending->kind = request->kind;
	pending->body_size = body_size;
	pending->body = body;
	pending->late_open = late->open;
	pending->late_release = late->release;
	pending->late_context = late->context;
	pending->late_has_content = late->has_content;
	pending->detached = 1U;

	error = userfs_enqueue(connection, pending);
	if (error != 0) {
		kern_free(body);
		kern_free(pending);
		return error;
	}

	/* Succeeded: the answer will call late_open. */
	return 0;
}

/*
 * Enqueues a pre-allocated notice on the connection and wakes RECEIVE/poll waiters.
 *
 * Never allocates and never fails; if the connection is already GONE, invokes
 * the notice's finish callback outside the lock immediately.
 */
void
userfs_post(
	struct userfs_connection *connection,
	struct userfs_event *event)
{
	struct userfs_notice *notice;
	uint64_t now_ms;
	unsigned long irq;
	int is_gone;

	/* Ignores missing connection or event pointers. */
	if (connection == NULL || event == NULL)
		return;

	/* Queues the notice unless the connection has already transitioned to GONE. */
	irq = spin_lock_irqsave(&connection->lock);

	is_gone = 0;
	if (connection->state == USERFS_CONNECTION_GONE) {
		is_gone = 1;
	} else {
		now_ms = clock_milliseconds(NULL);
		userfs_queue_put_notice(&connection->queue, event, now_ms);
		waitq_wake_all(&connection->arrival);
		poll_notify_object(connection);
	}

	spin_unlock_irqrestore(&connection->lock, irq);

	/* Runs cleanup directly outside the lock when the connection is already GONE. */
	if (is_gone != 0) {
		notice = (struct userfs_notice *)event;
		if (notice->finish != NULL)
			notice->finish(connection, notice);
	}
}

/*
 * Transitions a live connection to UNMOUNTED for normal unmount.
 *
 * Drains all ordinary requests with EIO while keeping queued RELEASE notices
 * available for RECEIVE, and leaves channel_generation unchanged.  Safe to call
 * repeatedly.
 */
void
userfs_connection_unmount(
	struct userfs_connection *connection)
{
	struct userfs_event *cleanup_head;
	struct userfs_event *event;
	struct userfs_pending *pending;
	unsigned long irq;

	/* Ignores a missing connection pointer. */
	if (connection == NULL)
		return;

	/* Transitions LIVE -> UNMOUNTED and drains requests in one lock hold. */
	cleanup_head = NULL;
	irq = spin_lock_irqsave(&connection->lock);

	if (connection->state != USERFS_CONNECTION_LIVE) {
		spin_unlock_irqrestore(&connection->lock, irq);
		return;
	}

	connection->state = USERFS_CONNECTION_UNMOUNTED;
	connection->change_sequence++;

	for (;;) {
		event = userfs_queue_drain_requests(&connection->queue);
		if (event == NULL)
			break;

		pending = (struct userfs_pending *)event;
		if (event->state == USERFS_EVENT_DONE && pending->detached == 0U) {
			/* Wakes the live waiter inside the lock and does not touch event afterward. */
			waitq_wake_all(&pending->waitq);
		} else {
			/* Links retired abandoned headers onto the local cleanup list. */
			pending = (struct userfs_pending *)event;
			if (pending->late_has_content != 0U)
				connection->contents--;
			event->next = cleanup_head;
			cleanup_head = event;
		}
	}

	waitq_wake_all(&connection->room);
	waitq_wake_all(&connection->arrival);
	poll_notify_object(connection);

	spin_unlock_irqrestore(&connection->lock, irq);

	/* Frees abandoned request headers outside connection->lock. */
	userfs_cleanup_retired_list(connection, cleanup_head, EIO);
}

/*
 * Transitions a connection to GONE on channel close or forced unmount.
 *
 * Increments channel_generation and drains every request and notice in one
 * continuous lock hold, waking live waiters before unlocking and freeing
 * abandoned headers and notices afterward.  Safe to call repeatedly.
 */
void
userfs_connection_gone(
	struct userfs_connection *connection)
{
	struct userfs_event *cleanup_head;
	unsigned long irq;

	/* Ignores a missing connection pointer. */
	if (connection == NULL)
		return;

	/* Marks GONE and drains the entire queue under one continuous lock hold. */
	cleanup_head = NULL;
	irq = spin_lock_irqsave(&connection->lock);

	userfs_connection_gone_locked(connection, &cleanup_head);

	spin_unlock_irqrestore(&connection->lock, irq);

	/* Finishes notices and abandoned headers outside connection->lock. */
	userfs_cleanup_retired_list(connection, cleanup_head, EIO);
}

#ifdef USERFS_HOST_TEST
/*
 * Attaches an open channel file to a connection for host tests.
 */
int
userfs_channel_attach_test(
	struct file *file,
	struct userfs_connection *connection)
{
	struct userfs_channel *channel;
	unsigned long irq;

	if (file == NULL || connection == NULL)
		return EINVAL;
	channel = cdev_file_private(file);
	if (channel == NULL)
		return EINVAL;

	irq = spin_lock_irqsave(&connection->lock);
	if (connection->state == USERFS_CONNECTION_GONE) {
		spin_unlock_irqrestore(&connection->lock, irq);
		return ENODEV;
	}
	userfs_connection_ref(connection);
	spin_unlock_irqrestore(&connection->lock, irq);

	irq = spin_lock_irqsave(&channel->lock);
	channel->conn = connection;
	channel->generation = connection->channel_generation;
	spin_unlock_irqrestore(&channel->lock, irq);
	return 0;
}

/*
 * Updates the recorded daemon process identity and generation for host tests.
 */
void
userfs_connection_set_daemon_test(
	struct userfs_connection *connection,
	struct process *daemon,
	uint64_t generation)
{
	unsigned long irq;

	if (connection == NULL)
		return;
	irq = spin_lock_irqsave(&connection->lock);
	connection->daemon = daemon;
	connection->daemon_generation = generation;
	spin_unlock_irqrestore(&connection->lock, irq);
}

/*
 * Simulates daemon takeover of a GONE connection onto a new channel for host tests.
 */
int
userfs_connection_takeover_test(
	struct file *new_file,
	struct userfs_connection *connection,
	struct process *daemon,
	uint64_t generation)
{
	struct userfs_channel *channel;
	unsigned long irq;
	uint64_t new_gen;

	if (new_file == NULL || connection == NULL)
		return EINVAL;
	channel = cdev_file_private(new_file);
	if (channel == NULL)
		return EINVAL;

	irq = spin_lock_irqsave(&connection->lock);
	if (connection->state != USERFS_CONNECTION_GONE) {
		spin_unlock_irqrestore(&connection->lock, irq);
		return EBUSY;
	}
	connection->state = USERFS_CONNECTION_LIVE;
	connection->channel_generation++;
	new_gen = connection->channel_generation;
	connection->change_sequence++;
	connection->daemon = daemon;
	connection->daemon_generation = generation;
	userfs_connection_ref(connection);
	spin_unlock_irqrestore(&connection->lock, irq);

	irq = spin_lock_irqsave(&channel->lock);
	channel->conn = connection;
	channel->generation = new_gen;
	spin_unlock_irqrestore(&channel->lock, irq);
	return 0;
}

/* Forwards host-test open to the static cdev open handler. */
int
userfs_channel_open_test(
	struct file *file)
{
	return userfs_channel_open(file);
}

/* Forwards host-test close to the static cdev close handler. */
int
userfs_channel_close_test(
	struct file *file)
{
	return userfs_channel_close(file);
}

/* Forwards host-test ioctl to the static cdev ioctl handler. */
int
userfs_channel_ioctl_test(
	struct file *file,
	unsigned long request,
	uintptr_t argument)
{
	return userfs_channel_ioctl(file, request, argument);
}

/* Forwards host-test poll to the static cdev poll handler. */
int
userfs_channel_poll_test(
	struct file *file,
	short requested,
	short *returned)
{
	return userfs_channel_poll(file, requested, returned);
}

/* Forwards host-test async_key query to the static cdev handler. */
const void *
userfs_channel_async_key_test(
	struct file *file)
{
	return userfs_channel_async_key(file);
}
#endif

/* Allocates per-open channel state for /dev/userfs. */
static int
userfs_channel_open(
	struct file *file)
{
	struct userfs_channel *channel;

	/* Refuses a missing file description. */
	if (file == NULL)
		return EINVAL;

	/* Allocates one unmounted channel descriptor for this open description. */
	channel = kern_calloc(1U, sizeof(*channel));
	if (channel == NULL)
		return ENOMEM;

	/* Initializes the channel lock before storing it in private data. */
	spin_init(&channel->lock, LOCK_RANK_USERFS_STATE, "userfs channel");
	channel->conn = NULL;
	channel->generation = 0ULL;
	channel->mounting = 0U;
	cdev_file_set_private(file, channel);

	/* Succeeded: /dev/userfs open is ready for MOUNT or close. */
	return 0;
}

/* Tears down a channel on final close and disconnects its current connection generation. */
static int
userfs_channel_close(
	struct file *file)
{
	struct userfs_channel *channel;
	struct userfs_connection *conn;
	uint64_t generation;
	unsigned long irq;

	/* Ignores a missing file or a file without channel state. */
	if (file == NULL)
		return 0;
	channel = cdev_file_private(file);
	if (channel == NULL)
		return 0;
	cdev_file_set_private(file, NULL);

	/* Detaches the connection pointer and generation under channel->lock. */
	irq = spin_lock_irqsave(&channel->lock);

	conn = channel->conn;
	generation = channel->generation;
	channel->conn = NULL;

	spin_unlock_irqrestore(&channel->lock, irq);

	/* Marks the connection GONE and tries unmounting under userfs_mounts_lock when owner. */
	if (conn != NULL) {
		userfs_mount_channel_close(conn, generation);
		userfs_connection_release(conn);
	}

	/* Frees the channel storage after dropping its connection reference. */
	kern_free(channel);

	/* Succeeded: channel closed. */
	return 0;
}

/* Dispatches /dev/userfs ioctl requests. */
static int
userfs_channel_ioctl(
	struct file *file,
	unsigned long request,
	uintptr_t argument)
{
	int error;

	/* Routes each supported ioctl command and refuses unknown ones with ENOTTY. */
	switch (request) {
	case USERFS_IOC_MOUNT:
		error = userfs_mount_request(file, argument);
		return error;
	case USERFS_IOC_RECEIVE:
		error = userfs_ioctl_receive(file, argument);
		return error;
	case USERFS_IOC_REPLY:
		error = userfs_ioctl_reply(file, argument);
		return error;
	case USERFS_IOC_FILL:
		error = userfs_ioctl_fill(file, argument);
		return error;
	case USERFS_IOC_SPACE:
		error = userfs_ioctl_space(file, argument);
		return error;
	default:
		return ENOTTY;
	}
}

/* Reports readiness and hangup status of a /dev/userfs channel. */
static int
userfs_channel_poll(
	struct file *file,
	short requested,
	short *returned)
{
	struct userfs_connection *conn;
	uint64_t generation;
	unsigned long irq;
	short revents;
	int error;

	/* Refuses a missing result pointer. */
	if (returned == NULL)
		return EINVAL;
	*returned = 0;

	/* Snapshots the attached connection and generation. */
	error = userfs_channel_snapshot(file, &conn, &generation);
	if (error != 0)
		return 0;

	/* Registers the connection as the poll wakeup object before inspecting its queue. */
	poll_wait_object(conn);

	/* Computes readiness under connection->lock without missing UNMOUNTED copying notices. */
	revents = 0;
	irq = spin_lock_irqsave(&conn->lock);

	if (generation != conn->channel_generation ||
	    conn->state == USERFS_CONNECTION_GONE) {
		revents = POLLHUP;
	} else if (conn->state == USERFS_CONNECTION_UNMOUNTED) {
		if (userfs_queue_has_waiting(&conn->queue) != 0)
			revents = (short)((requested & (POLLIN | POLLRDNORM)) | POLLHUP);
		else if (userfs_queue_has_notices(&conn->queue) != 0)
			revents = 0;
		else
			revents = POLLHUP;
	} else if (userfs_queue_has_waiting(&conn->queue) != 0) {
		revents = (short)(requested & (POLLIN | POLLRDNORM));
	}

	spin_unlock_irqrestore(&conn->lock, irq);

	/* Releases the snapshot connection reference and returns the readiness mask. */
	userfs_connection_release(conn);
	*returned = revents;
	return 0;
}

/* Returns the object whose readiness changes notify O_ASYNC owners. */
static const void *
userfs_channel_async_key(
	struct file *file)
{
	struct userfs_channel *channel;
	struct userfs_connection *conn;
	unsigned long irq;

	/* Refuses a missing file or uninitialized channel. */
	if (file == NULL)
		return NULL;
	channel = cdev_file_private(file);
	if (channel == NULL)
		return NULL;

	/* Reads the attached connection pointer under channel->lock. */
	irq = spin_lock_irqsave(&channel->lock);

	conn = channel->conn;

	spin_unlock_irqrestore(&channel->lock, irq);

	/* Reports the connection pointer (NULL before mount). */
	return conn;
}

/* Delivers one queued request or notice to the daemon via USERFS_IOC_RECEIVE. */
static int
userfs_ioctl_receive(
	struct file *file,
	uintptr_t argument)
{
	struct userfs_buffer buf;
	struct userfs_connection *conn;
	struct userfs_event *event;
	struct userfs_pending *pending;
	struct userfs_notice *notice;
	struct userfs_pending *free_pending;
	struct userfs_notice *finish_notice;
	void *tmp_buf;
	void *free_body;
	uint64_t generation;
	uint64_t observed;
	uint32_t copy_size;
	unsigned long irq;
	int nonblock;
	int error;
	int copy_error;
	int drained_error;
	int sleep_error;
	int finish_rc;
	int untake_rc;
	int loop_drained;

	/* Copies and validates the buffer descriptor before inspecting the connection. */
	error = copyin(argument, &buf, sizeof(buf));
	if (error != 0)
		return error;
	error = userfs_check_buffer(&buf, 1);
	if (error != 0)
		return error;

	/* Snapshots the mounted connection reference and channel generation. */
	error = userfs_channel_snapshot(file, &conn, &generation);
	if (error != 0)
		return error;

	/* Allocates the bounce buffer outside connection->lock before taking an event. */
	tmp_buf = kern_malloc(USERFS_MESSAGE_MAX);
	if (tmp_buf == NULL) {
		userfs_connection_release(conn);
		return ENOMEM;
	}

	nonblock = (cdev_file_status_flags(file) & O_NONBLOCK) != 0;

	/* Waits for an available event, copies it out in COPYING state, and commits or reverts. */
	for (;;) {
		/* Checks connection state and pops the next waiting event under connection->lock. */
		irq = spin_lock_irqsave(&conn->lock);

		for (;;) {
			if (generation != conn->channel_generation ||
			    conn->state == USERFS_CONNECTION_GONE) {
				spin_unlock_irqrestore(&conn->lock, irq);
				kern_free(tmp_buf);
				userfs_connection_release(conn);
				return ENODEV;
			}

			if (conn->state == USERFS_CONNECTION_UNMOUNTED &&
			    userfs_queue_has_waiting(&conn->queue) == 0 &&
			    userfs_queue_has_notices(&conn->queue) == 0) {
				spin_unlock_irqrestore(&conn->lock, irq);
				kern_free(tmp_buf);
				userfs_connection_release(conn);
				return ENODEV;
			}

			event = userfs_queue_take(&conn->queue);
			if (event != NULL)
				break;

			if (nonblock != 0) {
				spin_unlock_irqrestore(&conn->lock, irq);
				kern_free(tmp_buf);
				userfs_connection_release(conn);
				return EAGAIN;
			}

			observed = waitq_sequence(&conn->arrival);
			sleep_error = waitq_sleep(&conn->arrival,
						  &conn->lock,
						  observed,
						  0ULL,
						  WAITQ_INTERRUPTIBLE);
			if (sleep_error == EINTR) {
				spin_unlock_irqrestore(&conn->lock, irq);
				kern_free(tmp_buf);
				userfs_connection_release(conn);
				return EINTR;
			}
		}

		/* Serializes the message into tmp_buf while COPYING protects it from REPLY/abandon/drain. */
		if (event->id == 0ULL) {
			notice = (struct userfs_notice *)event;
			copy_size = (uint32_t)sizeof(struct userfs_request);
			kern_memcpy(tmp_buf, &notice->message, copy_size);
		} else {
			pending = (struct userfs_pending *)event;
			copy_size = pending->body_size;
			kern_memcpy(tmp_buf, pending->body, copy_size);
		}

		spin_unlock_irqrestore(&conn->lock, irq);

		/* Copies the request bytes and updated length to userspace unlocked. */
		copy_error = copyout(tmp_buf, (uintptr_t)buf.address, copy_size);
		if (copy_error == 0) {
			buf.length = copy_size;
			copy_error = copyout(&buf, argument, sizeof(buf));
		}

		/* Finalizes or reverts the COPYING event under connection->lock. */
		finish_notice = NULL;
		free_pending = NULL;
		free_body = NULL;
		loop_drained = 0;

		irq = spin_lock_irqsave(&conn->lock);

		if (copy_error == 0) {
			finish_rc = userfs_queue_finish_take(&conn->queue, event);
			if (finish_rc == 0) {
				if (event->id == 0ULL) {
					finish_notice = (struct userfs_notice *)event;
					if (conn->state == USERFS_CONNECTION_UNMOUNTED &&
					    userfs_queue_has_waiting(&conn->queue) == 0 &&
					    userfs_queue_has_notices(&conn->queue) == 0) {
						waitq_wake_all(&conn->arrival);
						poll_notify_object(conn);
					}
				} else if (event->state == USERFS_EVENT_ABANDONED) {
					/* Must capture body pointer before unlocking since REPLY/drain may free header. */
					pending = (struct userfs_pending *)event;
					free_body = pending->body;
					pending->body = NULL;
				}
			} else if (finish_rc == 1) {
				/* Drained while COPYING: wake waiter inside lock and loop for next state/notice. */
				pending = (struct userfs_pending *)event;
				waitq_wake_all(&pending->waitq);
				waitq_wake_all(&conn->room);
				if (pending->detached != 0U)
					free_pending = pending;
				loop_drained = 1;
			} else if (finish_rc == 2) {
				/* Drained abandoned request: reclaim outside lock and loop. */
				pending = (struct userfs_pending *)event;
				if (pending->late_has_content != 0U)
					conn->contents--;
				free_pending = pending;
				waitq_wake_all(&conn->room);
				loop_drained = 1;
			}
		} else {
			untake_rc = userfs_queue_untake(&conn->queue, event);
			if (untake_rc == 0) {
				/* Restored to waiting: wake RECEIVE and poll waiters. */
				waitq_wake_all(&conn->arrival);
				poll_notify_object(conn);
			} else if (untake_rc == 1) {
				/* Drained live request: wake waiter inside lock before returning EFAULT. */
				pending = (struct userfs_pending *)event;
				waitq_wake_all(&pending->waitq);
				waitq_wake_all(&conn->room);
				if (pending->detached != 0U)
					free_pending = pending;
			} else if (untake_rc == 2) {
				if (event->id == 0ULL) {
					finish_notice = (struct userfs_notice *)event;
					if (conn->state == USERFS_CONNECTION_UNMOUNTED &&
					    userfs_queue_has_waiting(&conn->queue) == 0 &&
					    userfs_queue_has_notices(&conn->queue) == 0) {
						waitq_wake_all(&conn->arrival);
						poll_notify_object(conn);
					}
				} else {
					pending = (struct userfs_pending *)event;
					if (pending->late_has_content != 0U)
						conn->contents--;
					free_pending = pending;
					waitq_wake_all(&conn->room);
				}
			}
		}

		spin_unlock_irqrestore(&conn->lock, irq);

		/* Runs notice completion, late_open and memory frees outside connection->lock. */
		if (finish_notice != NULL && finish_notice->finish != NULL)
			finish_notice->finish(conn, finish_notice);
		if (free_pending != NULL) {
			/* A detached request is only drained when the mount is over, which is EIO. */
			drained_error = EIO;
			if (copy_error != 0 && free_pending->detached == 0U)
				drained_error = copy_error;
			userfs_cleanup_abandoned_pending(conn,
							 free_pending,
							 drained_error,
							 NULL);
		} else if (free_body != NULL) {
			kern_free(free_body);
		}

		/* Returns after EFAULT or after a non-drained delivery. */
		if (copy_error != 0) {
			kern_free(tmp_buf);
			userfs_connection_release(conn);
			return copy_error;
		}
		if (loop_drained == 0) {
			kern_free(tmp_buf);
			userfs_connection_release(conn);
			return 0;
		}
	}
}

/* Accepts one daemon reply via USERFS_IOC_REPLY. */
static int
userfs_ioctl_reply(
	struct file *file,
	uintptr_t argument)
{
	struct userfs_buffer buf;
	struct userfs_reply reply;
	struct userfs_connection *conn;
	struct userfs_event *event;
	struct userfs_pending *pending;
	struct file *reply_file;
	struct process *caller;
	struct thread *thread;
	void *free_body;
	uint64_t generation;
	uint32_t kind;
	unsigned long irq;
	int error;
	int mapped_error;
	int finish_rc;

	/* Copies and validates the buffer descriptor. */
	error = copyin(argument, &buf, sizeof(buf));
	if (error != 0)
		return error;
	error = userfs_check_buffer(&buf, 0);
	if (error != 0)
		return error;

	/* Snapshots the mounted connection reference and channel generation. */
	error = userfs_channel_snapshot(file, &conn, &generation);
	if (error != 0)
		return error;

	/* Verifies that this channel still points to a LIVE connection before copying reply. */
	irq = spin_lock_irqsave(&conn->lock);

	if (generation != conn->channel_generation ||
	    conn->state != USERFS_CONNECTION_LIVE) {
		spin_unlock_irqrestore(&conn->lock, irq);
		userfs_connection_release(conn);
		return ENODEV;
	}

	spin_unlock_irqrestore(&conn->lock, irq);

	/* Copies the 128-byte reply payload from daemon memory; EFAULT leaves request queued. */
	error = copyin((uintptr_t)buf.address, &reply, sizeof(reply));
	if (error != 0) {
		userfs_connection_release(conn);
		return error;
	}

	/* Looks up the request in taken to learn its kind without exposing COPYING events. */
	irq = spin_lock_irqsave(&conn->lock);

	if (generation != conn->channel_generation ||
	    conn->state != USERFS_CONNECTION_LIVE) {
		spin_unlock_irqrestore(&conn->lock, irq);
		userfs_connection_release(conn);
		return ENODEV;
	}

	event = userfs_queue_find(&conn->queue, reply.id);
	if (event == NULL) {
		spin_unlock_irqrestore(&conn->lock, irq);
		userfs_connection_release(conn);
		return ENOENT;
	}

	pending = (struct userfs_pending *)event;
	kind = pending->kind;

	spin_unlock_irqrestore(&conn->lock, irq);

	/* Validates wire format against kind; EINVAL leaves the request in taken. */
	error = userfs_check_reply(&reply, buf.length, kind);
	if (error != 0) {
		userfs_connection_release(conn);
		return error;
	}

	/* Normalizes nonzero errors and resolves returned descriptor references unlocked. */
	reply_file = NULL;
	if (reply.error != 0U) {
		mapped_error = userfs_check_error(reply.error);
	} else {
		mapped_error = 0;
		if (kind == USERFS_OPEN || kind == USERFS_OPENDIR) {
			thread = curthread;
			caller = NULL;
			if (thread != NULL)
				caller = thread->proc;
			if (caller != NULL && caller->fd != NULL)
				reply_file = filedesc_get_ref(caller->fd, reply.descriptor);
			if (reply_file == NULL) {
				userfs_connection_release(conn);
				return EBADF;
			}
		}
	}

	/* Re-acquires connection->lock to finish the request atomically. */
	irq = spin_lock_irqsave(&conn->lock);

	if (generation != conn->channel_generation ||
	    conn->state != USERFS_CONNECTION_LIVE) {
		spin_unlock_irqrestore(&conn->lock, irq);
		if (reply_file != NULL)
			(void)file_close(reply_file);
		userfs_connection_release(conn);
		return ENODEV;
	}

	event = userfs_queue_find(&conn->queue, reply.id);
	if (event == NULL) {
		spin_unlock_irqrestore(&conn->lock, irq);
		if (reply_file != NULL)
			(void)file_close(reply_file);
		userfs_connection_release(conn);
		return ENOENT;
	}

	pending = (struct userfs_pending *)event;
	if (event->state == USERFS_EVENT_DELIVERED) {
		if (mapped_error == 0) {
			pending->result.attr = reply.attr;
			pending->result.replaced = reply.replaced;
			pending->result.replaced_nlink = reply.replaced_nlink;
			pending->result.flags = reply.flags;
			pending->result.file = reply_file;
		}
	}

	finish_rc = userfs_queue_finish(&conn->queue, event, mapped_error);
	if (finish_rc < 0) {
		spin_unlock_irqrestore(&conn->lock, irq);
		if (reply_file != NULL)
			(void)file_close(reply_file);
		userfs_connection_release(conn);
		return ENOENT;
	}

	/* Wakes room waiters whenever an outstanding request slot is freed. */
	waitq_wake_all(&conn->room);
	if (finish_rc == 0 && pending->detached == 0U) {
		/* Wakes the live waiter inside the lock and never touches pending afterward. */
		waitq_wake_all(&pending->waitq);

		spin_unlock_irqrestore(&conn->lock, irq);

		userfs_connection_release(conn);
		return 0;
	}

	/* Handles an abandoned or detached request: queue RELEASE_UNUSED for succeeded OPEN before unlocking. */
	if (pending->late_release != NULL && mapped_error == 0) {
		userfs_queue_put_notice(&conn->queue,
					&pending->late_release->event,
					clock_milliseconds(NULL));
		pending->late_release = NULL;
		waitq_wake_all(&conn->arrival);
		poll_notify_object(conn);
	} else if (pending->late_has_content != 0U) {
		conn->contents--;
	}

	free_body = pending->body;
	pending->body = NULL;

	spin_unlock_irqrestore(&conn->lock, irq);

	/* Closes unneeded file handles and runs late_open cleanup outside connection->lock. */
	if (pending->late_open != NULL) {
		pending->late_open(conn, pending, mapped_error, reply_file);
		if (free_body != NULL)
			kern_free(free_body);
		kern_free(pending);
	} else {
		if (reply_file != NULL)
			(void)file_close(reply_file);
		if (free_body != NULL)
			kern_free(free_body);
		kern_free(pending);
	}

	userfs_connection_release(conn);
	return 0;
}

/* Takes one FILL from the daemon that answers for a live mount. */
static int
userfs_ioctl_fill(
	struct file *file,
	uintptr_t argument)
{
	struct userfs_connection *conn;
	struct userfs_fill fill;
	uint64_t generation;
	unsigned long irq;
	int error;
	int dead;

	/* Returns ENXIO before the channel has been mounted. */
	error = userfs_channel_snapshot(file, &conn, &generation);
	if (error != 0)
		return error;

	/* Returns ENODEV if superseded or no longer LIVE. */
	irq = spin_lock_irqsave(&conn->lock);

	dead = 0;
	if (generation != conn->channel_generation ||
	    conn->state != USERFS_CONNECTION_LIVE)
		dead = 1;

	spin_unlock_irqrestore(&conn->lock, irq);

	if (dead != 0) {
		userfs_connection_release(conn);
		return ENODEV;
	}

	/* Copies the record; its address must be one a pointer of this machine holds. */
	error = copyin(argument, &fill, sizeof(fill));
	if (error == 0 && fill.address > (uint64_t)UINTPTR_MAX)
		error = EFAULT;
	if (error == 0)
		error = userfs_content_fill(conn, generation, &fill);

	userfs_connection_release(conn);

	/* Reports how the FILL went. */
	return error;
}

/*
 * Snapshots a channel's connection reference and generation under channel->lock.
 */
int
userfs_channel_snapshot(
	struct file *file,
	struct userfs_connection **conn_out,
	uint64_t *generation_out)
{
	struct userfs_channel *channel;
	struct userfs_connection *conn;
	uint64_t generation;
	unsigned long irq;

	/* Refuses a missing file or uninitialized channel. */
	if (file == NULL)
		return ENXIO;
	channel = cdev_file_private(file);
	if (channel == NULL)
		return ENXIO;

	/* Samples conn and generation together and retains conn before unlocking. */
	irq = spin_lock_irqsave(&channel->lock);

	conn = channel->conn;
	generation = channel->generation;
	if (conn != NULL)
		userfs_connection_ref(conn);

	spin_unlock_irqrestore(&channel->lock, irq);

	if (conn == NULL)
		return ENXIO;

	*conn_out = conn;
	*generation_out = generation;
	return 0;
}

/* Wait predicate for queue room becoming available or the connection leaving LIVE. */
static int
userfs_room_ready(
	void *context,
	int *error)
{
	struct userfs_connection *conn;

	conn = context;

	/* Stops waiting immediately with EIO if the connection is no longer LIVE. */
	if (conn->state != USERFS_CONNECTION_LIVE) {
		*error = EIO;
		return 1;
	}

	/* Stops waiting once fewer than 256 requests are outstanding. */
	if (conn->queue.outstanding < USERFS_QUEUE_MAX_OUTSTANDING) {
		*error = 0;
		return 1;
	}

	/* Keeps waiting. */
	return 0;
}

/* Wait predicate checking whether a queued request has transitioned to DONE. */
static int
userfs_request_done(
	void *context,
	int *error)
{
	struct userfs_pending *pending;

	pending = context;

	/* Stops waiting once REPLY or drain has moved the request to DONE. */
	if (pending->event.state == USERFS_EVENT_DONE) {
		*error = 0;
		return 1;
	}

	/* Keeps waiting. */
	return 0;
}

/* Validates one request path component string (allowing ".." for LOOKUP). */
static int
userfs_validate_request_name(
	const char *name,
	size_t *length_out)
{
	size_t length;
	size_t index;

	/* Measures the component name length without walking past the protocol limit. */
	length = kern_strlen(name);
	if (length == 0U)
		return EINVAL;
	if (length > USERFS_NAME_MAX)
		return ENAMETOOLONG;

	/* Rejects embedded directory separators. */
	for (index = 0U; index < length; index++) {
		if (name[index] == '/')
			return EINVAL;
	}

	*length_out = length;
	return 0;
}

/* Allocates and populates one wire request buffer with trailing NUL-terminated names. */
static int
userfs_build_request_body(
	const struct userfs_request *request,
	const char *name,
	const char *name2,
	void **body_out,
	uint32_t *size_out)
{
	struct userfs_request *wire;
	char *cursor;
	size_t len1;
	size_t len2;
	size_t total;
	int error;

	/* Rejects a second name when no first name is supplied. */
	if (name == NULL && name2 != NULL)
		return EINVAL;

	/* Validates optional component names before allocating memory. */
	len1 = 0U;
	len2 = 0U;
	total = sizeof(struct userfs_request);
	if (name != NULL) {
		error = userfs_validate_request_name(name, &len1);
		if (error != 0)
			return error;
		total += len1 + 1U;
	}
	if (name2 != NULL) {
		error = userfs_validate_request_name(name2, &len2);
		if (error != 0)
			return error;
		total += len2 + 1U;
	}

	/* Enforces the single-message size ceiling. */
	if (total > USERFS_MESSAGE_MAX)
		return ENAMETOOLONG;

	/* Allocates the wire message buffer. */
	wire = kern_malloc(total);
	if (wire == NULL)
		return ENOMEM;

	/* Copies the fixed header and sets record size and name offsets. */
	*wire = *request;
	wire->size = (uint32_t)total;
	wire->id = 0ULL;
	wire->name_offset = 0U;
	wire->name_length = 0U;
	wire->name2_offset = 0U;
	wire->name2_length = 0U;

	cursor = (char *)wire + sizeof(struct userfs_request);
	if (name != NULL) {
		wire->name_offset = (uint32_t)sizeof(struct userfs_request);
		wire->name_length = (uint32_t)len1;
		kern_memcpy(cursor, name, len1);
		cursor[len1] = '\0';
		cursor += len1 + 1U;
	}
	if (name2 != NULL) {
		wire->name2_offset = (uint32_t)(sizeof(struct userfs_request) + len1 + 1U);
		wire->name2_length = (uint32_t)len2;
		kern_memcpy(cursor, name2, len2);
		cursor[len2] = '\0';
	}

	*body_out = wire;
	*size_out = (uint32_t)total;
	return 0;
}

/* Finishes notices and frees abandoned request headers detached under connection->lock. */
static void
userfs_cleanup_retired_list(
	struct userfs_connection *conn,
	struct userfs_event *list,
	int error)
{
	struct userfs_event *event;
	struct userfs_notice *notice;
	struct userfs_pending *pending;

	/* Walks the detached list using event->next saved prior to each cleanup call. */
	while (list != NULL) {
		event = list;
		list = event->next;
		event->next = NULL;

		if (event->id == 0ULL) {
			notice = (struct userfs_notice *)event;
			if (notice->finish != NULL)
				notice->finish(conn, notice);
		} else {
			pending = (struct userfs_pending *)event;
			userfs_cleanup_abandoned_pending(conn, pending, error, NULL);
		}
	}
}

/* Runs optional late_open cleanup and frees one retired abandoned request header. */
static void
userfs_cleanup_abandoned_pending(
	struct userfs_connection *conn,
	struct userfs_pending *pending,
	int error,
	struct file *reply_file)
{
	void *free_body;

	/* Invokes late_open outside connection->lock when registered by the caller. */
	if (pending->late_open != NULL)
		pending->late_open(conn, pending, error, reply_file);
	else if (reply_file != NULL)
		(void)file_close(reply_file);

	free_body = pending->body;
	pending->body = NULL;
	if (free_body != NULL)
		kern_free(free_body);
	kern_free(pending);
}

/* Transitions conn to GONE and drains every event while holding conn->lock continuously. */
static void
userfs_connection_gone_locked(
	struct userfs_connection *conn,
	struct userfs_event **cleanup_out)
{
	struct userfs_event *cleanup_head;
	struct userfs_event *event;
	struct userfs_pending *pending;

	/* Returns immediately if another path already marked the connection GONE. */
	if (conn->state == USERFS_CONNECTION_GONE)
		return;

	conn->state = USERFS_CONNECTION_GONE;
	conn->channel_generation++;
	cleanup_head = *cleanup_out;

	/* Drains every request and notice in one continuous lock hold. */
	for (;;) {
		event = userfs_queue_drain(&conn->queue);
		if (event == NULL)
			break;

		if (event->id == 0ULL) {
			event->next = cleanup_head;
			cleanup_head = event;
		} else if (event->state == USERFS_EVENT_DONE &&
		    ((struct userfs_pending *)event)->detached == 0U) {
			/* Wakes live waiter inside the lock and never touches event afterward. */
			pending = (struct userfs_pending *)event;
			waitq_wake_all(&pending->waitq);
		} else {
			/* Collects retired abandoned requests onto the local cleanup list. */
			pending = (struct userfs_pending *)event;
			if (pending->late_has_content != 0U)
				conn->contents--;
			event->next = cleanup_head;
			cleanup_head = event;
		}
	}

	waitq_wake_all(&conn->room);
	waitq_wake_all(&conn->arrival);
	poll_notify_object(conn);
	*cleanup_out = cleanup_head;
}

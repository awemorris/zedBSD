/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The socket core.
 *
 * Address families register their creation hook here, and every socket
 * shares the generic state: reference count, lifecycle, the receive
 * queue with its packet and byte limits, the wait queues, the pending
 * error, and the common socket options.  Closing an endpoint runs the
 * family's close exactly once.
 */

#include "kern/net/socket.h"
#include "kern/net/packet-buf.h"
#include "kern/clock.h"
#include "kern/kmem.h"
#include "kern/poll.h"
#include "kern/sched.h"
#include "kern/signal.h"
#include "kern/syscall.h"
#include "kern/thread.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <hal/hal.h>

#define SOCKET_FAMILY_MAX 32U

/* The longest datagram an Internet socket takes: what the 16-bit length of IP and UDP counts. */
#define SOCKET_INTERNET_DATAGRAM_MAX 65535U

static const struct socket_family_ops *families[SOCKET_FAMILY_MAX];
static atomic_uint_t socket_count;
static struct spinlock socket_registry_lock;

/* The jumbo packets queued on all the sockets that are not streams together (socket_jumbo_take). */
static atomic_uint_t socket_datagram_jumbo;

static void socket_wake_queue(struct socket *socket, struct wait_queue *queue);
static int socket_receive_wait_locked(struct socket *socket, int flags);
static void socket_receive_uncount_locked(struct socket *socket, const struct packet_buf *packet);
static void socket_receive_recount_locked(struct socket *socket, const struct packet_buf *packet);
static void socket_free_packet_list(struct packet_buf *list);
static size_t socket_stream_tail_room_locked(const struct socket *socket);
static size_t socket_stream_tail_settle_locked(struct socket *socket);
static unsigned socket_datagram_packet_limit(const struct socket *socket);
static unsigned socket_jumbo_limit(void);
static int socket_jumbo_take(unsigned limit);
static void socket_jumbo_give(unsigned count);

/*
 * Initializes the family registry and the socket count.
 */
void
socket_core_init(
	void)
{
	kern_memset(families, 0, sizeof(families));
	atomic_store_release(&socket_count, 0);
	atomic_store_release(&socket_datagram_jumbo, 0);
	spin_init(&socket_registry_lock, LOCK_RANK_SOCKET_REGISTRY,
	    "socket registry");
}

/*
 * Registers the operations of an address family.
 */
int
socket_family_register(
	int family,
	const struct socket_family_ops *ops)
{
	unsigned long irq;
	int error;

	error = 0;

	/* Rejects a family out of range or operations without create. */
	if (family < 0 ||
	    family >= (int)SOCKET_FAMILY_MAX ||
	    ops == NULL ||
	    ops->create == NULL)
		return EINVAL;

	/* Installs the operations unless the family is taken. */
	irq = spin_lock_irqsave(&socket_registry_lock);

	if (families[family] != NULL)
		error = EEXIST;
	else
		families[family] = ops;

	spin_unlock_irqrestore(&socket_registry_lock, irq);

	/* Reports why the registration failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Initializes the generic part of a socket object.
 */
void
socket_init_object(
	struct socket *socket,
	int family,
	int type,
	int protocol,
	const struct socket_ops *ops)
{
	/* Starts open, referenced once, with the default buffer limits. */
	kern_memset(socket, 0, sizeof(*socket));
	socket->family = family;
	socket->type = type;
	socket->protocol = protocol;
	socket->ops = ops;
	refcount_init(&socket->refs, 1);
	spin_init(&socket->lock, LOCK_RANK_SOCKET, "socket");
	waitq_init(&socket->receive_waitq, "socket receive");
	waitq_init(&socket->receive_space_waitq, "socket receive space");
	waitq_init(&socket->send_waitq, "socket send");
	waitq_init(&socket->connect_waitq, "socket connect");
	waitq_init(&socket->accept_waitq, "socket accept");
	socket->lifecycle = SOCKET_OPEN;
	socket->receive_packet_limit = SOCKET_RECEIVE_MESSAGES_MAX;
	socket->receive_hiwat_bytes = SOCKET_BUFFER_DEFAULT;
	socket->send_hiwat_bytes = SOCKET_BUFFER_DEFAULT;
	socket->buffer_max_bytes = SOCKET_BUFFER_MAX;

	/* An internet datagram socket queues as many datagrams as its buffer takes. */
	socket->receive_packet_limit = socket_datagram_packet_limit(socket);
}

/*
 * Creates a socket through its address family.
 *
 * The system-wide socket count is claimed before the family creates the
 * socket and given back when that fails.
 */
int
socket_create(
	int family,
	int type,
	int protocol,
	struct socket **result)
{
	const struct socket_family_ops *family_ops;
	unsigned count;
	unsigned expected;
	unsigned long irq;
	int error;

	/* Rejects a missing result, a family out of range, or an unknown type. */
	if (result == NULL ||
	    family < 0 ||
	    family >= (int)SOCKET_FAMILY_MAX ||
	    (type != SOCK_RAW && type != SOCK_DGRAM && type != SOCK_STREAM))
		return EINVAL;

	/* Looks the family up. */
	irq = spin_lock_irqsave(&socket_registry_lock);

	family_ops = families[family];

	spin_unlock_irqrestore(&socket_registry_lock, irq);

	if (family_ops == NULL)
		return EAFNOSUPPORT;

	/* Claims a slot in the socket count. */
	for (;;) {
		count = atomic_load_acquire(&socket_count);
		if (count >= SOCKET_MAX)
			return ENFILE;
		expected = count;
		if (atomic_compare_exchange(&socket_count, &expected, count + 1U))
			break;
	}

	/* Lets the family create the socket, giving the slot back on failure. */
	error = family_ops->create(type, protocol, result);
	if (error != 0)
		(void)atomic_raw_fetch_add_relaxed(&socket_count.value,
		    (unsigned)-1);

	/* Reports why the creation failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Sets a socket-level option every family shares.
 *
 * SO_REUSEADDR, SO_TIMESTAMP, SO_KEEPALIVE, the buffer sizes, and the
 * timeouts are handled here; anything else is reported as ENOPROTOOPT.
 */
int
socket_setsockopt_common(
	struct socket *socket,
	int level,
	int option,
	const void *value,
	socklen_t length)
{
	struct timeval timeout;
	struct timespec duration;
	uint64_t ticks;
	unsigned long irq;
	int enabled;
	int requested;
	int error;

	/* Only socket-level options are handled here. */
	if (socket == NULL || level != SOL_SOCKET)
		return ENOPROTOOPT;

	/* SO_REUSEADDR is a flag consulted at bind time. */
	if (option == SO_REUSEADDR) {
		if (value == NULL || length != sizeof(enabled))
			return EINVAL;
		kern_memcpy(&enabled, value, sizeof(enabled));
		irq = spin_lock_irqsave(&socket->lock);
		socket->reuse_address = enabled != 0;
		spin_unlock_irqrestore(&socket->lock, irq);
		return 0;
	}

	/*
	 * SO_TIMESTAMP is stored here: a datagram protocol stamps what it
	 * queues while it is set, and a stream never reads it.
	 */
	if (option == SO_TIMESTAMP) {
		if (value == NULL || length != sizeof(enabled))
			return EINVAL;
		kern_memcpy(&enabled, value, sizeof(enabled));
		irq = spin_lock_irqsave(&socket->lock);

		socket->timestamp = enabled != 0;

		spin_unlock_irqrestore(&socket->lock, irq);

		/* Succeeded: the datagrams queued from now on are stamped or not. */
		return 0;
	}

	/*
	 * SO_KEEPALIVE is stored here and acted on by the protocol.  A
	 * protocol with no idle probe of its own simply never reads it.
	 */
	if (option == SO_KEEPALIVE) {
		if (value == NULL || length != sizeof(enabled))
			return EINVAL;
		kern_memcpy(&enabled, value, sizeof(enabled));
		irq = spin_lock_irqsave(&socket->lock);
		socket->keepalive = enabled != 0;
		spin_unlock_irqrestore(&socket->lock, irq);

		/* Lets the protocol start or stop its idle timer at once. */
		if (socket->ops != NULL && socket->ops->keepalive_changed != NULL)
			socket->ops->keepalive_changed(socket);
		return 0;
	}

	/* The buffer sizes are bounded (by the protocol's limit) and wake the waiters they affect. */
	if (option == SO_SNDBUF || option == SO_RCVBUF) {
		if (value == NULL || length != sizeof(requested))
			return EINVAL;
		kern_memcpy(&requested, value, sizeof(requested));
		if (requested < (int)SOCKET_BUFFER_MIN ||
		    (size_t)requested > socket->buffer_max_bytes)
			return EINVAL;
		irq = spin_lock_irqsave(&socket->lock);
		if (option == SO_SNDBUF) {
			socket->send_hiwat_bytes = (size_t)requested;
		} else {
			socket->receive_hiwat_bytes = (size_t)requested;
			socket->receive_packet_limit = socket_datagram_packet_limit(socket);
		}
		waitq_wake_all(&socket->receive_space_waitq);
		waitq_wake_all(&socket->send_waitq);
		spin_unlock_irqrestore(&socket->lock, irq);
		if (socket->ops != NULL && socket->ops->buffer_changed != NULL)
			socket->ops->buffer_changed(socket, option);
		poll_notify_object(socket);
		return 0;
	}

	/* The timeouts are converted to ticks, rounding up. */
	if (option != SO_RCVTIMEO && option != SO_SNDTIMEO)
		return ENOPROTOOPT;
	if (value == NULL || length != sizeof(timeout))
		return EINVAL;
	kern_memcpy(&timeout, value, sizeof(timeout));
	if (timeout.tv_sec < 0 ||
	    timeout.tv_usec < 0 ||
	    timeout.tv_usec >= 1000000)
		return EINVAL;
	duration.tv_sec = timeout.tv_sec;
	duration.tv_nsec = timeout.tv_usec * 1000L;
	error = kern_duration_to_ticks_ceil(&duration, &ticks);
	if (error != 0)
		return error;

	/* Records the timeout. */
	irq = spin_lock_irqsave(&socket->lock);

	if (option == SO_RCVTIMEO)
		socket->receive_timeout_ticks = ticks;
	else
		socket->send_timeout_ticks = ticks;

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Reports the set timeout. */
	return 0;
}

/*
 * Reads a socket-level option every family shares.
 */
int
socket_getsockopt_common(
	struct socket *socket,
	int level,
	int option,
	void *value,
	socklen_t *length)
{
	struct timeval timeout;
	struct timespec duration;
	uint64_t ticks;
	unsigned long irq;
	int error;
	int result;
	int enabled;
	int configured;

	/* Only socket-level options are handled here. */
	if (socket == NULL || level != SOL_SOCKET)
		return ENOPROTOOPT;

	/* SO_ERROR reads and clears the pending error. */
	if (option == SO_ERROR) {
		if (value == NULL || length == NULL || *length < sizeof(error))
			return EINVAL;
		error = socket_take_error(socket);
		kern_memcpy(value, &error, sizeof(error));
		*length = sizeof(error);
		return 0;
	}

	/*
	 * The identity options are constants.  The current protocols do not
	 * implement out-of-band data, hence a live socket can never be
	 * positioned at an OOB mark.
	 */
	if (option == SO_TYPE ||
	    option == SO_DOMAIN ||
	    option == SO_PROTOCOL ||
	    option == SO_ATMARK) {
		if (value == NULL || length == NULL || *length < sizeof(result))
			return EINVAL;
		if (option == SO_TYPE)
			result = socket->type;
		else if (option == SO_DOMAIN)
			result = socket->family;
		else if (option == SO_PROTOCOL)
			result = socket->protocol;
		else
			result = 0;
		kern_memcpy(value, &result, sizeof(result));
		*length = sizeof(result);
		return 0;
	}

	/* SO_REUSEADDR, SO_KEEPALIVE and SO_TIMESTAMP report their stored flags. */
	if (option == SO_REUSEADDR ||
	    option == SO_KEEPALIVE ||
	    option == SO_TIMESTAMP) {
		if (value == NULL || length == NULL || *length < sizeof(enabled))
			return EINVAL;
		irq = spin_lock_irqsave(&socket->lock);
		if (option == SO_REUSEADDR)
			enabled = socket->reuse_address != 0;
		else if (option == SO_KEEPALIVE)
			enabled = socket->keepalive != 0;
		else
			enabled = socket->timestamp != 0;
		spin_unlock_irqrestore(&socket->lock, irq);
		kern_memcpy(value, &enabled, sizeof(enabled));
		*length = sizeof(enabled);
		return 0;
	}

	/* The buffer sizes report the configured limits. */
	if (option == SO_SNDBUF || option == SO_RCVBUF) {
		if (value == NULL ||
		    length == NULL ||
		    *length < sizeof(configured))
			return EINVAL;
		irq = spin_lock_irqsave(&socket->lock);
		if (option == SO_SNDBUF)
			configured = (int)socket->send_hiwat_bytes;
		else
			configured = (int)socket->receive_hiwat_bytes;
		spin_unlock_irqrestore(&socket->lock, irq);
		kern_memcpy(value, &configured, sizeof(configured));
		*length = sizeof(configured);
		return 0;
	}

	/* The timeouts are converted back from ticks. */
	if (option != SO_RCVTIMEO && option != SO_SNDTIMEO)
		return ENOPROTOOPT;
	if (value == NULL || length == NULL || *length < sizeof(timeout))
		return EINVAL;
	irq = spin_lock_irqsave(&socket->lock);

	if (option == SO_RCVTIMEO)
		ticks = socket->receive_timeout_ticks;
	else
		ticks = socket->send_timeout_ticks;

	spin_unlock_irqrestore(&socket->lock, irq);

	kern_ticks_to_timespec(ticks, &duration);
	timeout.tv_sec = duration.tv_sec;
	timeout.tv_usec = duration.tv_nsec / 1000L;
	kern_memcpy(value, &timeout, sizeof(timeout));
	*length = sizeof(timeout);

	/* Reports the read timeout. */
	return 0;
}

/*
 * Reads and clears the pending error of a socket.
 */
int
socket_take_error(
	struct socket *socket)
{
	int error;
	unsigned long irq;

	/* Rejects a missing socket. */
	if (socket == NULL)
		return EINVAL;

	/* Takes the error under the lock. */
	irq = spin_lock_irqsave(&socket->lock);

	error = socket->error;
	socket->error = 0;

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Reports the taken error. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Clears what a received datagram came with, to none of it kept.
 */
void
socket_receive_info_clear(
	struct socket_receive_info *info)
{
	/* Nothing is given until a datagram that kept it is taken. */
	info->hop_limit = -1;
	info->traffic_class = -1;
	info->traffic_class_version = 0;
	info->time_known = 0;
	info->seconds = 0;
	info->nanoseconds = 0;
}

/*
 * Copies what a queued datagram kept of what it came with.
 *
 * Each part the packet kept is given; the parts it did not keep are left
 * as they are.
 */
void
socket_receive_info_take(
	const struct packet_buf *packet,
	struct socket_receive_info *info)
{
	/* The hop limit an IPv6 datagram came with. */
	if (packet->hop_limit_known)
		info->hop_limit = (int)packet->hop_limit;

	/* The Type of Service byte or traffic class, and of which version. */
	if (packet->receive_class_version != 0) {
		info->traffic_class = (int)packet->receive_class;
		info->traffic_class_version = (int)packet->receive_class_version;
	}

	/* When it was queued. */
	if (packet->receive_time_known) {
		info->time_known = 1;
		info->seconds = packet->receive_seconds;
		info->nanoseconds = packet->receive_nanoseconds;
	}
}

/*
 * Records a pending error and wakes every waiter to see it.
 *
 * The first error is kept until read.
 */
void
socket_set_error(
	struct socket *socket,
	int error)
{
	unsigned long irq;

	/* Ignores a missing socket or no error. */
	if (socket == NULL || error == 0)
		return;

	/* Keeps the first error and wakes everyone. */
	irq = spin_lock_irqsave(&socket->lock);

	if (socket->error == 0)
		socket->error = error;
	waitq_wake_all(&socket->receive_waitq);
	waitq_wake_all(&socket->receive_space_waitq);
	waitq_wake_all(&socket->send_waitq);
	waitq_wake_all(&socket->connect_waitq);
	waitq_wake_all(&socket->accept_waitq);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* The polls following the socket look again. */
	poll_notify_object(socket);
}

/*
 * Takes a reference on a socket.
 */
void
socket_ref(
	struct socket *socket)
{
	/* Ignores a missing socket. */
	if (socket != NULL)
		refcount_get(&socket->refs);
}

/*
 * Takes a reference on a socket unless its last reference is going away.
 */
int
socket_tryref(
	struct socket *socket)
{
	int acquired;

	/* A missing socket cannot be referenced. */
	if (socket == NULL)
		return 0;

	/* Tries the reference count. */
	acquired = refcount_tryget(&socket->refs);

	/* Reports whether the reference was taken. */
	return acquired;
}

/*
 * Closes the endpoint of a socket exactly once.
 *
 * The socket is marked closing and shut down in both directions before
 * the family's endpoint close runs, and closed afterwards.
 */
void
socket_close_endpoint(
	struct socket *socket)
{
	unsigned long irq;
	int close;

	close = 0;

	/* A family without an endpoint close needs nothing here. */
	if (socket == NULL ||
	    socket->ops == NULL ||
	    socket->ops->endpoint_close == NULL)
		return;

	/* Only the first closer moves the socket out of the open state. */
	irq = spin_lock_irqsave(&socket->lock);

	if (socket->lifecycle == SOCKET_OPEN) {
		socket->lifecycle = SOCKET_CLOSING;
		socket->read_shutdown = 1;
		socket->write_shutdown = 1;
		waitq_wake_all(&socket->receive_waitq);
		waitq_wake_all(&socket->receive_space_waitq);
		waitq_wake_all(&socket->send_waitq);
		waitq_wake_all(&socket->connect_waitq);
		waitq_wake_all(&socket->accept_waitq);
		close = 1;
	}

	spin_unlock_irqrestore(&socket->lock, irq);

	if (!close)
		return;

	/* Closes the endpoint, then publishes the closed state. */
	socket->ops->endpoint_close(socket);
	irq = spin_lock_irqsave(&socket->lock);

	socket->lifecycle = SOCKET_CLOSED;
	waitq_wake_all(&socket->receive_waitq);
	waitq_wake_all(&socket->receive_space_waitq);
	waitq_wake_all(&socket->send_waitq);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* The polls following the socket look again. */
	poll_notify_object(socket);
}

/*
 * Drops a reference on a socket and destroys it with the last.
 *
 * The receive queue is drained and the family's close frees the object.
 */
void
socket_release(
	struct socket *socket)
{
	struct packet_buf *packet;
	struct packet_buf *packets;
	unsigned long irq;
	unsigned jumbo;

	/* Only the last reference destroys. */
	if (socket == NULL || !refcount_put(&socket->refs))
		return;

	/* Closes the endpoint and detaches the receive queue. */
	socket_close_endpoint(socket);
	irq = spin_lock_irqsave(&socket->lock);

	if (socket->lifecycle == SOCKET_OPEN)
		socket->lifecycle = SOCKET_CLOSING;
	packets = socket->receive_head;
	socket->receive_head = NULL;
	socket->receive_tail = NULL;
	socket->receive_packets = 0;
	jumbo = socket->receive_jumbo;
	socket->receive_jumbo = 0;
	socket->receive_bytes = 0;
	waitq_wake_all(&socket->receive_waitq);
	waitq_wake_all(&socket->receive_space_waitq);
	waitq_wake_all(&socket->send_waitq);
	waitq_wake_all(&socket->connect_waitq);
	waitq_wake_all(&socket->accept_waitq);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* The jumbo packets the queue held no longer count against the other sockets. */
	if (socket->type != SOCK_STREAM)
		socket_jumbo_give(jumbo);

	/* The polls following the socket look again. */
	poll_notify_object(socket);

	/* Frees the queued packets. */
	for (;;) {
		packet = packets;
		if (packet == NULL)
			break;
		packets = packet->next;
		packet_buf_free(packet);
	}

	/* Lets the family free the object and gives the count slot back. */
	if (socket->ops != NULL && socket->ops->close != NULL)
		socket->ops->close(socket);
	(void)atomic_raw_fetch_add_relaxed(&socket_count.value, (unsigned)-1);
}

/*
 * Reports the number of sockets.
 */
unsigned
socket_count_current(
	void)
{
	unsigned count;

	count = atomic_load_acquire(&socket_count);

	/* Reports the sampled count. */
	return count;
}

/*
 * Queues a received packet on a socket without waiting.
 *
 * The packet is consumed: dropped with ENOBUFS when the queue is full or
 * EPIPE when the socket is no longer open.
 */
int
socket_enqueue_packet(
	struct socket *socket,
	struct packet_buf *packet)
{
	unsigned long irq;
	unsigned limit;
	int jumbo;
	int shared;
	int taken;
	int error;

	/* Rejects a missing socket or packet. */
	if (socket == NULL || packet == NULL) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/*
	 * A jumbo packet for a socket that is not a stream counts against all
	 * of them; the bound is read before the socket lock, as the pool has
	 * its own.
	 */
	jumbo = packet->capacity > PACKET_BUF_STORAGE_SIZE;
	shared = jumbo && socket->type != SOCK_STREAM;
	limit = 0;
	if (shared)
		limit = socket_jumbo_limit();

	/* Drops the packet when the socket is closed or the queue is full. */
	irq = spin_lock_irqsave(&socket->lock);

	/*
	 * A datagram socket keeps no more than SOCKET_RECEIVE_JUMBO_MAX jumbo
	 * packets queued, so a reader that does not read cannot hold the few
	 * jumbo packets every interface's receive needs (TCP's queue is
	 * bounded by its window instead).
	 */
	if (socket->lifecycle != SOCKET_OPEN ||
	    (socket->receive_packet_limit != 0 &&
	    socket->receive_packets >= socket->receive_packet_limit) ||
	    packet->length > socket->receive_hiwat_bytes ||
	    socket->receive_bytes > socket->receive_hiwat_bytes - packet->length ||
	    (jumbo && socket->type != SOCK_STREAM && socket->receive_jumbo >= SOCKET_RECEIVE_JUMBO_MAX)) {
		if (socket->lifecycle != SOCKET_OPEN)
			error = EPIPE;
		else
			error = ENOBUFS;
		spin_unlock_irqrestore(&socket->lock, irq);
		packet_buf_free(packet);
		return error;
	}

	/*
	 * And no more than the jumbo packets all of them may hold, checked and
	 * counted in one step, so that sockets left unread cannot take the
	 * reserve of the drivers' receive.  Nothing below fails.
	 */
	if (shared) {
		taken = socket_jumbo_take(limit);
		if (!taken) {
			spin_unlock_irqrestore(&socket->lock, irq);
			packet_buf_free(packet);
			return ENOBUFS;
		}
	}

	/* Appends the packet and wakes one receiver. */
	packet->next = NULL;
	if (socket->receive_tail != NULL)
		socket->receive_tail->next = packet;
	else
		socket->receive_head = packet;
	socket->receive_tail = packet;
	socket->receive_packets++;
	socket->receive_bytes += packet->length;
	if (jumbo)
		socket->receive_jumbo++;
	waitq_wake_one(&socket->receive_waitq);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Tells the pollers of the socket that data arrived. */
	socket_poll_notify(socket);

	/* Reports the queued packet. */
	return 0;
}

/*
 * Queues stream data for receive, adding it to the last queued packet when
 * it fits there.
 *
 * A stream has no boundaries to keep, and the packets come from one small
 * pool the whole stack shares, so small segments are gathered into the room
 * left at the end of the packet already waiting rather than each holding a
 * packet of its own.  A packet that does not fit is queued as it is, after
 * its first bytes brought a waiting one that holds fewer up to
 * SOCKET_STREAM_PACKET_BYTES: every packet but the last then holds at least
 * that many, which a window counted in bytes relies on.  No more than that
 * is copied, so a run of full-size segments, larger than that, soon goes in
 * uncopied whatever waited before it.  Nothing is taken unless all of it
 * is.  The packet is consumed either way; the result is that of the
 * queueing.
 */
int
socket_enqueue_stream(
	struct socket *socket,
	struct packet_buf *packet)
{
	int error;

	/* Queues it with no count to advance. */
	error = socket_enqueue_stream_advance(socket, packet, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the data is queued. */
	return 0;
}

/*
 * Queues stream data for receive as socket_enqueue_stream does, and adds
 * the bytes queued to *next in the same hold of the socket lock (nothing
 * when the data is not taken).  next is a count the socket lock guards:
 * TCP's receive_next, so that the acknowledgement a segment carries and
 * the window the queue leaves always agree (one built between the two
 * would acknowledge the old point with the window already narrowed, which
 * the peer counts as a duplicate acknowledgement).  next may be NULL.
 */
int
socket_enqueue_stream_advance(
	struct socket *socket,
	struct packet_buf *packet,
	uint32_t *next)
{
	unsigned long irq;
	int copied;
	int error;

	/* Rejects a missing socket or packet. */
	if (socket == NULL || packet == NULL) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* Queues it under the socket lock. */
	irq = spin_lock_irqsave(&socket->lock);

	error = socket_enqueue_stream_locked(socket, packet, next, &copied);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* A packet the queue did not take is freed. */
	if (error != 0) {
		packet_buf_free(packet);
		return error;
	}

	/* A packet whose bytes were all copied into the waiting one is done with. */
	if (copied)
		packet_buf_free(packet);

	/* Tells the pollers of the socket that data arrived. */
	socket_poll_notify(socket);

	/* Reports the queued data. */
	return 0;
}

/*
 * The part of socket_enqueue_stream_advance done under the socket lock, for
 * a caller that holds it already: queues the payload (waking one reader) and
 * moves *next, or takes nothing and reports why.  The caller frees a refused
 * packet, and, when *copied is set, a taken one whose bytes were all copied
 * into the waiting packet; after the lock is released, it tells the pollers
 * (socket_poll_notify).
 */
int
socket_enqueue_stream_locked(
	struct socket *socket,
	struct packet_buf *packet,
	uint32_t *next,
	int *copied)
{
	struct packet_buf *tail;
	size_t room;
	size_t fill;
	size_t queued;
	int jumbo;

	/* The caller keeps the packet unless it is queued whole. */
	*copied = 0;

	/* Takes nothing on a closed socket. */
	if (socket->lifecycle != SOCKET_OPEN)
		return EPIPE;

	/* Nor past the byte limit. */
	if (packet->length > socket->receive_hiwat_bytes ||
	    socket->receive_bytes > socket->receive_hiwat_bytes - packet->length)
		return ENOBUFS;

	/* The bytes the count moves by once they are queued. */
	queued = packet->length;

	/* All of it fits at the end of the waiting packet. */
	tail = socket->receive_tail;
	room = socket_stream_tail_room_locked(socket);
	if (packet->length > room)
		room = socket_stream_tail_settle_locked(socket);
	if (packet->length <= room) {
		kern_memcpy(tail->data + tail->length, packet->data,
		    packet->length);
		tail->length += packet->length;
		socket->receive_bytes += packet->length;

		/* Moves the caller's count with the data, under the same hold of the lock. */
		if (next != NULL)
			*next += (uint32_t)queued;

		/* Wakes one reader. */
		waitq_wake_one(&socket->receive_waitq);
		*copied = 1;
		return 0;
	}

	/* Else a packet of its own, when the queue takes one more. */
	if (socket->receive_packet_limit != 0 &&
	    socket->receive_packets >= socket->receive_packet_limit)
		return ENOBUFS;

	/* The waiting packet, while it holds too few bytes, brought up to enough of them first. */
	fill = 0;
	if (room != 0 && tail->length < SOCKET_STREAM_PACKET_BYTES)
		fill = SOCKET_STREAM_PACKET_BYTES - tail->length;
	if (fill > room)
		fill = room;
	if (fill != 0) {
		kern_memcpy(tail->data + tail->length, packet->data, fill);
		tail->length += fill;
		socket->receive_bytes += fill;
		(void)packet_buf_pull(packet, fill);
	}

	/* The rest appended. */
	jumbo = packet->capacity > PACKET_BUF_STORAGE_SIZE;
	packet->next = NULL;
	if (socket->receive_tail != NULL)
		socket->receive_tail->next = packet;
	else
		socket->receive_head = packet;
	socket->receive_tail = packet;
	socket->receive_packets++;
	socket->receive_bytes += packet->length;
	if (jumbo)
		socket->receive_jumbo++;

	/* Moves the caller's count with the data, under the same hold of the lock. */
	if (next != NULL)
		*next += (uint32_t)queued;

	/* Wakes one reader. */
	waitq_wake_one(&socket->receive_waitq);

	/* Succeeded: the queue holds the packet now. */
	return 0;
}

/*
 * Reports whether the receive queue would take length bytes of stream data
 * in packets packets (socket_enqueue_stream_locked, one after another): a
 * caller that must not be refused asks first.  It may say no for packets
 * that would still fit by being copied together, never yes for ones that
 * would be refused.  The caller holds the socket lock.
 */
int
socket_stream_takes_locked(
	const struct socket *socket,
	size_t length,
	unsigned packets)
{
	size_t room;

	/* Nothing on a closed socket. */
	if (socket->lifecycle != SOCKET_OPEN)
		return 0;

	/* Nor past the byte limit. */
	if (length > socket->receive_hiwat_bytes ||
	    socket->receive_bytes > socket->receive_hiwat_bytes - length)
		return 0;

	/* What all fits at the end of the waiting packet needs no packet. */
	room = socket_stream_tail_room_locked(socket);
	if (length <= room)
		return 1;

	/* Else the queue must take each as a packet of its own. */
	if (socket->receive_packet_limit != 0 &&
	    socket->receive_packets + packets > socket->receive_packet_limit)
		return 0;

	/* Succeeded: the queue takes it. */
	return 1;
}

/*
 * Queues a packet on a socket, waiting for room in its receive queue.
 *
 * The packet is consumed either way.  A full queue reports EAGAIN when
 * the caller cannot wait or the timeout expires.
 */
int
socket_enqueue_packet_wait(
	struct socket *socket,
	struct packet_buf *packet,
	int flags,
	uint64_t timeout_ticks)
{
	uint64_t deadline;
	uint64_t sequence;
	unsigned long irq;
	int full;
	int error;

	deadline = 0;
	error = 0;

	/* Rejects a missing socket or packet, or unknown flags. */
	if (socket == NULL || packet == NULL || (flags & ~MSG_DONTWAIT) != 0) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* Converts the timeout to a deadline. */
	if (timeout_ticks != 0 &&
	    syscall_restart_deadline_after(timeout_ticks, &deadline) != 0) {
		packet_buf_free(packet);
		return EOVERFLOW;
	}

	/* Queues the packet as soon as it fits. */
	irq = spin_lock_irqsave(&socket->lock);

	for (;;) {
		full = 0;
		if ((socket->receive_packet_limit != 0 &&
		     socket->receive_packets >= socket->receive_packet_limit) ||
		    packet->length > socket->receive_hiwat_bytes ||
		    socket->receive_bytes >
		    socket->receive_hiwat_bytes - packet->length)
			full = 1;

		/* A closed or read-shut socket takes nothing more. */
		if (socket->lifecycle != SOCKET_OPEN || socket->read_shutdown) {
			error = EPIPE;
			break;
		}

		/* Appends the packet and wakes one receiver. */
		if (!full) {
			packet->next = NULL;
			if (socket->receive_tail != NULL)
				socket->receive_tail->next = packet;
			else
				socket->receive_head = packet;
			socket->receive_tail = packet;
			socket->receive_packets++;
			socket->receive_bytes += packet->length;
			waitq_wake_one(&socket->receive_waitq);
			break;
		}

		/* Gives up without a thread to sleep, or past the deadline. */
		if ((flags & MSG_DONTWAIT) != 0 || thread_current() == NULL) {
			error = EAGAIN;
			break;
		}

		if (deadline != 0 && sched_ticks() >= deadline) {
			error = EAGAIN;
			break;
		}

		/* Sleeps until a receiver makes room. */
		sequence = waitq_sequence(&socket->receive_space_waitq);
		error = waitq_sleep(&socket->receive_space_waitq,
		    &socket->lock, sequence, deadline, WAITQ_INTERRUPTIBLE);

		/* EAGAIN from the sleep is a wakeup that came before it: the room is looked at again. */
		if (error == EAGAIN) {
			error = 0;
			continue;
		}

		/* The send timeout is EAGAIN; anything else ends the wait. */
		if (error == ETIMEDOUT)
			error = EAGAIN;
		if (error != 0)
			break;
	}

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Frees an unqueued packet, or announces the queued one. */
	if (error != 0)
		packet_buf_free(packet);
	else
		poll_notify_object(socket);

	/* Reports why the queueing failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Puts a packet back at the front of a socket's receive queue.
 *
 * The packet is consumed; a socket that is no longer open drops it.
 */
int
socket_requeue_packet_front(
	struct socket *socket,
	struct packet_buf *packet)
{
	unsigned long irq;

	/* Rejects a missing socket or packet. */
	if (socket == NULL || packet == NULL) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* A closed socket takes nothing back. */
	irq = spin_lock_irqsave(&socket->lock);

	if (socket->lifecycle != SOCKET_OPEN) {
		spin_unlock_irqrestore(&socket->lock, irq);
		packet_buf_free(packet);
		return EPIPE;
	}

	/* Links the packet at the head and wakes one receiver. */
	packet->next = socket->receive_head;
	socket->receive_head = packet;
	if (socket->receive_tail == NULL)
		socket->receive_tail = packet;
	socket_receive_recount_locked(socket, packet);
	waitq_wake_one(&socket->receive_waitq);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Tells the pollers of the socket that data is back. */
	socket_poll_notify(socket);

	/* Reports the requeued packet. */
	return 0;
}

/*
 * Takes the next packet from a socket's receive queue.
 *
 * An empty queue reports a pending error, EPIPE on a closed socket, or
 * EAGAIN when the caller cannot wait or the receive timeout expires.
 */
int
socket_dequeue_packet(
	struct socket *socket,
	int flags,
	struct packet_buf **result)
{
	unsigned long irq;
	int error;

	/* Rejects a missing socket or result, or unknown flags. */
	if (socket == NULL || result == NULL || (flags & ~MSG_DONTWAIT) != 0)
		return EINVAL;

	/* Waits under the socket lock for a queued packet. */
	irq = spin_lock_irqsave(&socket->lock);

	error = socket_receive_wait_locked(socket, flags);
	if (error != 0) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return error;
	}

	/* Unlinks the head packet and wakes the senders waiting for room. */
	*result = socket->receive_head;
	socket->receive_head = (*result)->next;
	if (socket->receive_head == NULL)
		socket->receive_tail = NULL;
	(*result)->next = NULL;
	socket_receive_uncount_locked(socket, *result);
	waitq_wake_all(&socket->receive_space_waitq);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Reports the taken packet. */
	return 0;
}

/*
 * Waits until a stream socket has data or an end-of-stream marker queued.
 *
 * Acquires and releases socket->lock.  On success, *queued receives the queued
 * byte count, or 0 when an empty end-of-stream marker sits at the head.
 */
int
socket_wait_stream(
	struct socket *socket,
	int flags,
	size_t *queued)
{
	unsigned long irq;
	int error;

	/* Rejects a missing socket or output, or unknown flags. */
	if (socket == NULL || queued == NULL || (flags & ~MSG_DONTWAIT) != 0)
		return EINVAL;

	*queued = 0;

	/* Waits under the socket lock until the queue is no longer empty. */
	irq = spin_lock_irqsave(&socket->lock);

	error = socket_receive_wait_locked(socket, flags);
	if (error != 0) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return error;
	}

	/* Reports 0 for an empty end-of-stream marker, else the queued bytes. */
	if (socket->receive_head->length == 0)
		*queued = 0;
	else
		*queued = socket->receive_bytes;

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Succeeded: data or an end-of-stream marker is waiting. */
	return 0;
}

/*
 * Takes a chain of queued packets totaling up to limit bytes without waiting.
 *
 * Acquires socket->lock once and transfers ownership of the returned chain to
 * the caller, which must free each packet or return unconsumed packets via
 * socket_return_stream().  Sets *partial to 1 when the final packet in the
 * chain extends past limit.  Wakes receive_space_waitq once if anything was
 * taken.
 */
struct packet_buf *
socket_take_stream(
	struct socket *socket,
	size_t limit,
	int *partial)
{
	struct packet_buf *head;
	struct packet_buf *list_head;
	struct packet_buf *list_tail;
	struct packet_buf *packet;
	size_t total;
	unsigned long irq;

	if (partial != NULL)
		*partial = 0;

	/* Rejects a missing socket. */
	if (socket == NULL)
		return NULL;

	/* Takes packets from the head under one lock hold. */
	irq = spin_lock_irqsave(&socket->lock);

	head = socket->receive_head;
	if (head == NULL) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return NULL;
	}

	/* An empty end-of-stream marker at the head is returned alone. */
	if (head->length == 0) {
		socket->receive_head = head->next;
		if (socket->receive_head == NULL)
			socket->receive_tail = NULL;
		head->next = NULL;
		socket_receive_uncount_locked(socket, head);
		waitq_wake_all(&socket->receive_space_waitq);
		spin_unlock_irqrestore(&socket->lock, irq);
		return head;
	}

	/* Zero-byte data requests leave queued data packets untouched. */
	if (limit == 0) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return NULL;
	}

	/* Collects packets up to limit bytes, stopping before any end marker. */
	list_head = NULL;
	list_tail = NULL;
	total = 0;
	while (socket->receive_head != NULL) {
		packet = socket->receive_head;
		if (packet->length == 0)
			break;

		socket->receive_head = packet->next;
		if (socket->receive_head == NULL)
			socket->receive_tail = NULL;
		packet->next = NULL;
		socket_receive_uncount_locked(socket, packet);

		if (list_tail == NULL)
			list_head = packet;
		else
			list_tail->next = packet;
		list_tail = packet;

		if (packet->length > limit - total) {
			if (partial != NULL)
				*partial = 1;
			break;
		}

		total += packet->length;
		if (total == limit)
			break;
	}

	/* Wakes senders waiting for queue room once for the whole batch. */
	if (list_head != NULL)
		waitq_wake_all(&socket->receive_space_waitq);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Reports the taken packet chain. */
	return list_head;
}

/*
 * Returns unconsumed packets to the head of a stream socket's receive queue.
 *
 * Consumes ownership of list under one hold of socket->lock, preserving
 * packet order.  If the socket is no longer open, frees every packet in list
 * instead.  Wakes one receiver and notifies pollers when packets are kept.
 */
void
socket_return_stream(
	struct socket *socket,
	struct packet_buf *list)
{
	struct packet_buf *packet;
	struct packet_buf *list_tail;
	unsigned long irq;

	/* Ignores an empty chain. */
	if (list == NULL)
		return;

	/* Frees the chain when no socket exists to hold it. */
	if (socket == NULL) {
		socket_free_packet_list(list);
		return;
	}

	/* A closed socket discards the returned chain. */
	irq = spin_lock_irqsave(&socket->lock);

	if (socket->lifecycle != SOCKET_OPEN) {
		spin_unlock_irqrestore(&socket->lock, irq);
		socket_free_packet_list(list);
		return;
	}

	/* Accounts for every packet and prepends the chain to the queue head. */
	list_tail = NULL;
	for (packet = list; packet != NULL; packet = packet->next) {
		socket_receive_recount_locked(socket, packet);
		list_tail = packet;
	}
	list_tail->next = socket->receive_head;
	socket->receive_head = list;
	if (socket->receive_tail == NULL)
		socket->receive_tail = list_tail;
	waitq_wake_one(&socket->receive_waitq);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Tells the pollers of the socket that data is back. */
	socket_poll_notify(socket);
}

/*
 * Wakes the receivers of a socket.
 */
void
socket_wake_receive(
	struct socket *socket)
{
	/* Ignores a missing socket. */
	if (socket != NULL)
		socket_wake_queue(socket, &socket->receive_waitq);
}

/*
 * Wakes the senders of a socket.
 */
void
socket_wake_send(
	struct socket *socket)
{
	/* Ignores a missing socket. */
	if (socket != NULL)
		socket_wake_queue(socket, &socket->send_waitq);
}

/*
 * Wakes the connectors of a socket.
 */
void
socket_wake_connect(
	struct socket *socket)
{
	/* Ignores a missing socket. */
	if (socket != NULL)
		socket_wake_queue(socket, &socket->connect_waitq);
}

/*
 * Wakes the acceptors of a socket.
 */
void
socket_wake_accept(
	struct socket *socket)
{
	/* Ignores a missing socket. */
	if (socket != NULL)
		socket_wake_queue(socket, &socket->accept_waitq);
}

/*
 * Reports the readiness of a socket from its generic state.
 */
int
socket_poll_common(
	struct socket *socket,
	short events,
	short *revents)
{
	short result;
	unsigned long irq;

	result = 0;

	/* Rejects a missing socket or result. */
	if (socket == NULL || revents == NULL)
		return EINVAL;

	/* Derives readiness from the queue, the shutdowns, and the error. */
	irq = spin_lock_irqsave(&socket->lock);

	if (socket->receive_head != NULL ||
	    socket->read_shutdown ||
	    socket->lifecycle != SOCKET_OPEN)
		result |= events & (POLLIN | POLLRDNORM);
	if (socket->error != 0)
		result |= POLLERR;
	if (socket->lifecycle != SOCKET_OPEN || socket->read_shutdown)
		result |= POLLHUP;
	if (!socket->write_shutdown && socket->lifecycle == SOCKET_OPEN)
		result |= events & (POLLOUT | POLLWRNORM);

	/*
	 * A socket being closed reports an error.  This end's own write
	 * shutdown only withholds POLLOUT; it is not an error.
	 */
	if (socket->lifecycle != SOCKET_OPEN)
		result |= POLLERR;

	spin_unlock_irqrestore(&socket->lock, irq);

	*revents = result;

	/* Reports the derived readiness. */
	return 0;
}

/*
 * Reports the longest datagram a socket takes in one call.
 */
size_t
socket_datagram_max(
	const struct socket *socket)
{
	size_t length;

	/* AF_UNIX keeps to the standard packet. */
	if (socket->family == AF_UNIX)
		return PACKET_BUF_STORAGE_SIZE;

	/* The other families but the Internet ones send one frame. */
	if (socket->family != AF_INET && socket->family != AF_INET6)
		return PACKET_BUF_FRAME_STORAGE_SIZE;

	/* An Internet datagram is as long as its 16-bit length counts, where a packet holds that much. */
	length = PACKET_BUF_MAX_STORAGE_SIZE;
	if (length > SOCKET_INTERNET_DATAGRAM_MAX)
		length = SOCKET_INTERNET_DATAGRAM_MAX;

	/* Succeeded: the longest Internet datagram. */
	return length;
}

/*
 * Marks a socket as one poll or select has looked at, before the caller
 * reads its readiness.
 */
void
socket_poll_watch(
	struct socket *socket)
{
	/* Published before the readiness the poll then reads. */
	__atomic_store_n(&socket->polled, 1U, __ATOMIC_RELAXED);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
}

/*
 * Tells the system's polls of a change of a socket's readiness the caller
 * has made, unless no poll has ever looked at the socket.
 */
void
socket_poll_notify(
	struct socket *socket)
{
	unsigned polled;

	/* The change is published before the mark is read. */
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	polled = __atomic_load_n(&socket->polled, __ATOMIC_RELAXED);
	if (polled == 0)
		return;

	/* The polls of this socket, and of the sockets that read its state, scan again. */
	poll_notify_object(socket);
}

/* Wakes one wait queue of a socket under its lock and notifies pollers. */
static void
socket_wake_queue(
	struct socket *socket,
	struct wait_queue *queue)
{
	unsigned long irq;

	/* Ignores a missing socket. */
	if (socket == NULL)
		return;

	/* Wakes under the lock so that a sleeper never misses the sequence. */
	irq = spin_lock_irqsave(&socket->lock);

	waitq_wake_all(queue);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Tells the pollers of the socket that its state changed. */
	socket_poll_notify(socket);
}

/* Waits under socket->lock until a packet is queued, or reports why the wait ended. */
static int
socket_receive_wait_locked(
	struct socket *socket,
	int flags)
{
	uint64_t deadline;
	uint64_t sequence;
	int error;

	/* Converts the receive timeout to a deadline. */
	deadline = 0;
	if (socket->receive_timeout_ticks != 0 &&
	    syscall_restart_deadline_after(socket->receive_timeout_ticks,
	    &deadline) != 0)
		return EOVERFLOW;

	/* Waits for a packet, reporting whatever ends the wait first. */
	while (socket->receive_head == NULL) {
		if (socket->error != 0) {
			error = socket->error;
			socket->error = 0;
			return error;
		}

		if (socket->lifecycle != SOCKET_OPEN)
			return EPIPE;

		if ((flags & MSG_DONTWAIT) != 0 || thread_current() == NULL)
			return EAGAIN;

		if (deadline != 0 && sched_ticks() >= deadline)
			return EAGAIN;

		/* Sleeps until a packet arrives. */
		sequence = waitq_sequence(&socket->receive_waitq);
		error = waitq_sleep(&socket->receive_waitq, &socket->lock,
		    sequence, deadline, WAITQ_INTERRUPTIBLE);
		if (error == EINTR)
			return EINTR;

		if (error == ETIMEDOUT)
			return EAGAIN;
	}

	/* Succeeded: at least one packet is queued. */
	return 0;
}

/* Subtracts a dequeued packet from the socket's receive accounting under socket->lock. */
static void
socket_receive_uncount_locked(
	struct socket *socket,
	const struct packet_buf *packet)
{
	if (socket->receive_packets != 0)
		socket->receive_packets--;
	if (socket->receive_bytes >= packet->length)
		socket->receive_bytes -= packet->length;
	if (packet->capacity > PACKET_BUF_STORAGE_SIZE && socket->receive_jumbo != 0) {
		socket->receive_jumbo--;
		if (socket->type != SOCK_STREAM)
			socket_jumbo_give(1U);
	}
}

/* Adds a returned packet back into the socket's receive accounting under socket->lock. */
static void
socket_receive_recount_locked(
	struct socket *socket,
	const struct packet_buf *packet)
{
	socket->receive_packets++;
	socket->receive_bytes += packet->length;
	if (packet->capacity > PACKET_BUF_STORAGE_SIZE) {
		socket->receive_jumbo++;

		/* Counted back without the bound: the packet was just taken from this queue. */
		if (socket->type != SOCK_STREAM)
			(void)atomic_raw_fetch_add_relaxed(&socket_datagram_jumbo.value, 1U);
	}
}

/* Frees every packet in a singly linked packet chain. */
static void
socket_free_packet_list(
	struct packet_buf *list)
{
	struct packet_buf *next;

	/* Walks the chain, clearing next pointers as each packet is released. */
	while (list != NULL) {
		next = list->next;
		list->next = NULL;
		packet_buf_free(list);
		list = next;
	}
}

/*
 * Reports the room at the end of the packet waiting last on a stream's
 * receive queue, when it is unshared: up to one frame's storage, so that a
 * jumbo packet's larger storage does not gather every segment into a copy
 * under the lock.  The caller holds the socket lock.
 */
static size_t
socket_stream_tail_room_locked(
	const struct socket *socket)
{
	const struct packet_buf *tail;
	size_t limit;
	size_t used;
	unsigned references;

	/* No packet waits. */
	tail = socket->receive_tail;
	if (tail == NULL)
		return 0;

	/* One shared with another owner is not written to. */
	references = refcount_load(&tail->refcount);
	if (references != 1U)
		return 0;

	/* What its storage, within one frame's, holds past its data. */
	limit = tail->capacity;
	if (limit > PACKET_BUF_FRAME_STORAGE_SIZE)
		limit = PACKET_BUF_FRAME_STORAGE_SIZE;
	used = (size_t)(tail->data - tail->storage) + tail->length;
	if (used >= limit)
		return 0;

	/* Succeeded: the bytes that fit. */
	return limit - used;
}

/*
 * Moves the bytes of a stream's last queued packet to the start of its
 * storage when they lie too near its end for it to come to hold
 * SOCKET_STREAM_PACKET_BYTES (those before them went to the packet before,
 * or were read), and reports the bytes more it takes then.  The headers
 * there are lost; no one reads them now.  The caller holds the socket lock,
 * and a reader takes a packet off the queue before it looks at its bytes,
 * so no one sees them move.
 */
static size_t
socket_stream_tail_settle_locked(
	struct socket *socket)
{
	struct packet_buf *tail;
	size_t room;
	unsigned references;

	/* The room as it is. */
	tail = socket->receive_tail;
	room = socket_stream_tail_room_locked(socket);

	/* None waits, or it can hold enough where its bytes are. */
	if (tail == NULL || tail->length + room >= SOCKET_STREAM_PACKET_BYTES)
		return room;

	/* One shared with another owner is not written to. */
	references = refcount_load(&tail->refcount);
	if (references != 1U)
		return room;

	/* The bytes, fewer than a packet's least, go to the start of the storage. */
	kern_memmove(tail->storage, tail->data, tail->length);
	tail->data = tail->storage;

	/* Succeeded: the storage past them is room now. */
	room = socket_stream_tail_room_locked(socket);
	return room;
}

/*
 * Returns how many datagrams an internet datagram socket's receive queue
 * holds: as many packets as SO_RCVBUF's bytes fill (each datagram takes a
 * packet of PACKET_BUF_STORAGE_SIZE however short it is), so that the
 * buffer a program asks for is the one it gets, as on BSD and Linux, where
 * the buffer is counted in the memory the queued packets take.  The count
 * is kept to an eighth of the packet pool, which every socket and the
 * drivers' receive share.  Other sockets keep the count they were made
 * with.
 */
static unsigned
socket_datagram_packet_limit(
	const struct socket *socket)
{
	size_t packets;
	size_t largest;

	/* Only an internet datagram socket follows its buffer. */
	if (socket->type != SOCK_DGRAM ||
	    (socket->family != AF_INET && socket->family != AF_INET6))
		return socket->receive_packet_limit;

	/* The packets the buffer fills, at least the default and at most an eighth of the pool. */
	packets = socket->receive_hiwat_bytes / PACKET_BUF_STORAGE_SIZE;
	largest = PACKET_BUF_POOL_COUNT / 8U;
	if (packets > largest)
		packets = largest;
	if (packets < SOCKET_RECEIVE_MESSAGES_MAX)
		packets = SOCKET_RECEIVE_MESSAGES_MAX;

	/* The datagrams the queue holds. */
	return (unsigned)packets;
}

/*
 * Reports how many jumbo packets the sockets that are not streams may hold
 * together: those the pool got at boot, less the drivers' reserve.
 */
static unsigned
socket_jumbo_limit(
	void)
{
	struct packet_buf_pool_usage usage;

	/* A pool that came out short may have no more than the reserve. */
	packet_buf_pool_usage(&usage);
	if (usage.jumbo_total <= usage.jumbo_reserve)
		return 0;

	/* Succeeded: the jumbo packets beyond the reserve. */
	return usage.jumbo_total - usage.jumbo_reserve;
}

/*
 * Counts one more jumbo packet against that bound; returns 0 when the bound
 * is reached.
 */
static int
socket_jumbo_take(
	unsigned limit)
{
	unsigned count;
	unsigned expected;
	int exchanged;

	/* Another CPU that counts in between makes the exchange fail and the check run again. */
	for (;;) {
		count = atomic_load_acquire(&socket_datagram_jumbo);
		if (count >= limit)
			return 0;
		expected = count;
		exchanged = atomic_compare_exchange(&socket_datagram_jumbo, &expected, count + 1U);
		if (exchanged)
			break;
	}

	/* Succeeded: the packet is counted. */
	return 1;
}

/* Gives back count of the jumbo packets counted by socket_jumbo_take. */
static void
socket_jumbo_give(
	unsigned count)
{
	(void)atomic_raw_fetch_add_relaxed(&socket_datagram_jumbo.value, 0U - count);
}

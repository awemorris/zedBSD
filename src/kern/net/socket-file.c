/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The file wrapper around a socket.
 *
 * A socket is exposed to user space as a pseudo file whose operations
 * forward to the socket's own operations.  A file can be reserved before
 * its socket exists so that a descriptor is guaranteed before the socket
 * is created.
 */

#include "kern/net/socket.h"
#include "kern/file.h"
#include "kern/filedesc.h"
#include "kern/poll.h"
#include "kern/uaccess.h"

#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/ioctl.h>
#include <stdint.h>

static ssize_t socket_file_read(struct file *file, void *buffer, size_t length);
static ssize_t socket_file_write(struct file *file, const void *buffer, size_t length);
static int socket_file_ioctl(struct file *file, unsigned long request, uintptr_t argument);
static int socket_file_close(struct file *file);
static int socket_file_poll(struct file *file, short events, short *revents);
static int socket_file_nread(struct socket *socket, uintptr_t argument);
static const void *socket_file_async_key(struct file *file);

static const struct file_ops socket_file_ops = {
	.read = socket_file_read,
	.write = socket_file_write,
	.ioctl = socket_file_ioctl,
	.poll = socket_file_poll,
	.async_key = socket_file_async_key,
	.close = socket_file_close,
};

/*
 * Creates a file for a socket.
 */
int
socket_file_create(
	struct socket *socket,
	struct file **result)
{
	int error;

	/* Rejects a missing socket or result. */
	if (socket == NULL || result == NULL)
		return EINVAL;

	/* Reserves a file and attaches the socket to it. */
	error = socket_file_reserve(result);
	if (error == 0)
		error = socket_file_attach(*result, socket);

	/* Releases the file when the attachment failed. */
	if (error != 0 && *result != NULL) {
		(void)file_close(*result);
		*result = NULL;
	}

	/* Reports why the creation failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reserves a socket file with no socket attached yet.
 */
int
socket_file_reserve(
	struct file **result)
{
	int error;

	/* Rejects a missing result. */
	if (result == NULL)
		return EINVAL;

	/* Creates an empty read-write pseudo file. */
	*result = NULL;

	/* Reports why the creation failed. */
	error = file_create_pseudo(&socket_file_ops, O_RDWR, NULL, result);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Attaches a socket to a reserved socket file.
 */
int
socket_file_attach(
	struct file *file,
	struct socket *socket)
{
	/* Rejects anything but an empty socket file and a socket. */
	if (file == NULL ||
	    file->f_ops != &socket_file_ops ||
	    file->f_data != NULL ||
	    socket == NULL)
		return EINVAL;

	file->f_data = socket;

	/* Reports the attachment. */
	return 0;
}

/*
 * Finds the socket behind a file, or none for another kind of file.
 */
struct socket *
socket_from_file(
	struct file *file)
{
	/* Only a socket file carries a socket. */
	if (file == NULL)
		return NULL;
	if (file->f_ops != &socket_file_ops)
		return NULL;

	/* Reports the attached socket, or none while reserved. */
	return file->f_data;
}

/*
 * References the socket file behind a descriptor.
 */
int
socket_file_ref_get(
	struct filedesc *fd,
	int descriptor,
	struct socket_file_ref *reference)
{
	/* Rejects a missing reference. */
	if (reference == NULL)
		return EINVAL;

	/* References the file and finds its socket. */
	reference->file = filedesc_get_ref(fd, descriptor);
	reference->socket = socket_from_file(reference->file);

	/*
	 * A descriptor without a socket is released again.  A descriptor that
	 * names no file is a bad descriptor; one that names a file that is not
	 * a socket is the wrong kind of object.
	 */
	if (reference->socket == NULL) {
		if (reference->file == NULL)
			return EBADF;
		(void)file_close(reference->file);
		reference->file = NULL;
		return ENOTSOCK;
	}

	/* Reports the referenced socket file. */
	return 0;
}

/*
 * Releases a socket file reference.
 */
void
socket_file_ref_put(
	struct socket_file_ref *reference)
{
	/* Ignores a missing reference. */
	if (reference == NULL)
		return;

	/* Drops the file reference and clears the record. */
	if (reference->file != NULL)
		(void)file_close(reference->file);
	reference->file = NULL;
	reference->socket = NULL;
}

/*
 * Combines a file's non-blocking mode with the message flags of a call.
 */
unsigned
socket_file_effective_flags(
	const struct socket_file_ref *reference,
	int message_flags)
{
	unsigned flags;

	/* A non-blocking file makes every call non-blocking. */
	flags = 0;
	if (reference != NULL &&
	    reference->file != NULL &&
	    (file_status_flags_get(reference->file) & O_NONBLOCK) != 0)
		flags |= MSG_DONTWAIT;

	/* Copies the supported message flags. */
	if ((message_flags & MSG_DONTWAIT) != 0)
		flags |= MSG_DONTWAIT;
	if ((message_flags & MSG_NOSIGNAL) != 0)
		flags |= MSG_NOSIGNAL;
	if ((message_flags & MSG_PEEK) != 0)
		flags |= MSG_PEEK;
	if ((message_flags & MSG_TRUNC) != 0)
		flags |= MSG_TRUNC;
	if ((message_flags & MSG_WAITALL) != 0)
		flags |= MSG_WAITALL;
	if ((message_flags & MSG_CMSG_CLOEXEC) != 0)
		flags |= MSG_CMSG_CLOEXEC;
	if ((message_flags & MSG_CMSG_CLOFORK) != 0)
		flags |= MSG_CMSG_CLOFORK;

	/* Reports the combined flags. */
	return flags;
}

/* Reads from a socket file as a receive without an address. */
static ssize_t
socket_file_read(
	struct file *file,
	void *buffer,
	size_t length)
{
	struct socket *socket;
	ssize_t result;
	int flags;

	/* Rejects a file without a socket or a socket that cannot receive. */
	socket = socket_from_file(file);
	if (socket == NULL)
		return -EBADF;
	if ((socket->type != SOCK_STREAM &&
	     socket->type != SOCK_DGRAM &&
	     socket->type != SOCK_RAW) ||
	    socket->ops == NULL ||
	    socket->ops->recvfrom == NULL)
		return -EOPNOTSUPP;

	/* A non-blocking file receives without waiting. */
	if ((file_status_flags_get(file) & O_NONBLOCK) != 0)
		flags = MSG_DONTWAIT;
	else
		flags = 0;

	/* Receives through the socket. */
	result = socket->ops->recvfrom(socket, buffer, length, flags, NULL, NULL);

	/* Reports the receive result. */
	return result;
}

/* Writes to a socket file as a send without an address. */
static ssize_t
socket_file_write(
	struct file *file,
	const void *buffer,
	size_t length)
{
	struct socket *socket;
	ssize_t result;
	int flags;

	/* Rejects a file without a socket or a socket that cannot send. */
	socket = socket_from_file(file);
	if (socket == NULL)
		return -EBADF;
	if ((socket->type != SOCK_STREAM && socket->type != SOCK_DGRAM) ||
	    socket->ops == NULL ||
	    socket->ops->sendto == NULL)
		return -EOPNOTSUPP;

	/* A non-blocking file sends without waiting. */
	if ((file_status_flags_get(file) & O_NONBLOCK) != 0)
		flags = MSG_DONTWAIT;
	else
		flags = 0;

	/* Sends through the socket. */
	result = socket->ops->sendto(socket, buffer, length, flags, NULL, 0);

	/* Reports the send result. */
	return result;
}

/*
 * Tells whether write(2) on the file is taken straight from the caller's
 * pinned pages: a stream socket whose protocol copies from them.
 */
int
socket_file_takes_pinned(
	struct file *file)
{
	struct socket *socket;

	/* A socket file of a protocol that takes the pages. */
	socket = socket_from_file(file);
	if (socket == NULL || socket->type != SOCK_STREAM || socket->ops == NULL ||
	    socket->ops->send_pinned == NULL)
		return 0;

	/* Succeeded: it does. */
	return 1;
}

/*
 * Writes to a socket file from the caller's pinned pages, as a send
 * without an address: the protocol copies the bytes into its own buffers.
 */
ssize_t
socket_file_write_pinned(
	struct file *file,
	const struct uaccess_pin *pin,
	size_t length)
{
	struct socket *socket;
	ssize_t result;
	int status_flags;
	int flags;

	/* Rejects a file that does not take the pages. */
	socket = socket_from_file(file);
	if (socket == NULL || socket->ops == NULL || socket->ops->send_pinned == NULL)
		return -EOPNOTSUPP;

	/* A non-blocking file sends without waiting. */
	status_flags = file_status_flags_get(file);
	if ((status_flags & O_NONBLOCK) != 0)
		flags = MSG_DONTWAIT;
	else
		flags = 0;

	/* Sends through the socket. */
	result = socket->ops->send_pinned(socket, pin, 0, length, flags);

	/* Reports the send result. */
	return result;
}

/*
 * Tells whether read(2) on the file goes straight into the caller's user
 * buffer: a stream socket whose protocol implements recv_user.
 */
int
socket_file_takes_user_reads(
	struct file *file)
{
	struct socket *socket;

	/* A socket file of a protocol that writes directly into user pages. */
	socket = socket_from_file(file);
	if (socket == NULL || socket->type != SOCK_STREAM || socket->ops == NULL ||
	    socket->ops->recv_user == NULL)
		return 0;

	/* Succeeded: it does. */
	return 1;
}

/*
 * Reads from a socket file straight into a user buffer of the current
 * vmspace, without an address: the protocol waits first and pins only what
 * it gives.
 */
ssize_t
socket_file_read_user(
	struct file *file,
	uintptr_t address,
	size_t length)
{
	struct socket *socket;
	ssize_t result;
	int status_flags;
	int flags;

	/* Rejects a file that does not support direct user reads. */
	socket = socket_from_file(file);
	if (socket == NULL || socket->ops == NULL || socket->ops->recv_user == NULL)
		return -EOPNOTSUPP;

	/* A non-blocking file receives without waiting. */
	status_flags = file_status_flags_get(file);
	if ((status_flags & O_NONBLOCK) != 0)
		flags = MSG_DONTWAIT;
	else
		flags = 0;

	/* Receives through the socket. */
	result = socket->ops->recv_user(socket, address, length, flags);

	/* Reports the receive result. */
	return result;
}

/* Forwards an ioctl to the socket. */
static int
socket_file_ioctl(
	struct file *file,
	unsigned long request,
	uintptr_t argument)
{
	struct socket *socket;
	int count;
	int error;

	/* A reserved wrapper may be discarded before an endpoint is attached. */
	socket = socket_from_file(file);
	if (socket == NULL) {
		/* A socket that is not attached has nothing queued to read. */
		if (request == FIONREAD) {
			count = 0;
			error = copyout(&count, argument, sizeof(count));
			if (error != 0)
				return error;
		}
		return 0;
	}

	/*
	 * The byte count is answered here, before the protocol sees the
	 * request: the internet sockets refuse every request that is not a
	 * query to a caller that is not the super-user.
	 */
	if (request == FIONREAD) {
		error = socket_file_nread(socket, argument);
		if (error != 0)
			return error;

		/* Succeeded: the count was copied out. */
		return 0;
	}

	/* Rejects a socket without an ioctl operation. */
	if (socket->ops == NULL || socket->ops->ioctl == NULL)
		return ENOTTY;

	/* Forwards the request. */

	/* Reports why the socket's failed. */
	error = socket->ops->ioctl(socket, request, argument);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Copies out how many bytes are queued for reading on a socket.
 *
 * The count is the whole receive queue, so a datagram socket reports every
 * datagram together, as FreeBSD does; it is never less than the next
 * datagram, which is what a caller sizing a buffer needs.  The count is cut
 * to INT32_MAX because it is an int.
 */
static int
socket_file_nread(
	struct socket *socket,
	uintptr_t argument)
{
	unsigned long irq;
	size_t queued;
	int count;
	int error;

	/* Samples the queued bytes. */
	irq = spin_lock_irqsave(&socket->lock);

	/* A protocol that queues its data itself counts it; the others use the receive queue. */
	if (socket->ops != NULL && socket->ops->readable_bytes != NULL)
		queued = socket->ops->readable_bytes(socket);
	else
		queued = socket->receive_bytes;

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Cuts the count to what an int holds. */
	if (queued > (size_t)INT32_MAX)
		queued = (size_t)INT32_MAX;
	count = (int)queued;

	/* Hands the count to the caller, outside the socket's lock. */
	error = copyout(&count, argument, sizeof(count));
	if (error != 0)
		return error;

	/* Succeeded: the count was copied out. */
	return 0;
}

/*
 * Names the object an owner is told of the readiness of: the socket.
 *
 * A socket reports its changes to the pollers only once something has
 * watched it, so asking for the key marks it watched, as a poll would.
 */
static const void *
socket_file_async_key(
	struct file *file)
{
	struct socket *socket;

	/* A file without a socket cannot be followed. */
	socket = socket_from_file(file);
	if (socket == NULL)
		return NULL;

	/* Marks the socket watched so that its changes are told. */
	socket_poll_watch(socket);

	/* Reports the socket, which the poll and the wake-ups name. */
	return socket;
}

/* Closes the socket when its file is closed. */
static int
socket_file_close(
	struct file *file)
{
	struct socket *socket;

	/* A file without a socket has nothing to close. */
	socket = socket_from_file(file);
	if (socket == NULL)
		return EBADF;

	/* Detaches the socket, closes its endpoint, and drops the file's reference. */
	file->f_data = NULL;
	socket_close_endpoint(socket);
	socket_release(socket);

	/* Reports the closed socket. */
	return 0;
}

/* Polls the socket, through its own poll operation when it has one. */
static int
socket_file_poll(
	struct file *file,
	short events,
	short *revents)
{
	struct socket *socket;
	int error;

	/* A file without a socket cannot be polled. */
	socket = socket_from_file(file);
	if (socket == NULL)
		return EBADF;

	/* Marks the socket watched before its readiness is read, so a change after the read is told, and follows it. */
	socket_poll_watch(socket);
	poll_wait_object(socket);

	/* Uses the socket's poll, or the common queue-based one. */
	if (socket->ops != NULL && socket->ops->poll != NULL)
		error = socket->ops->poll(socket, events, revents);
	else
		error = socket_poll_common(socket, events, revents);

	/* Reports why the poll failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

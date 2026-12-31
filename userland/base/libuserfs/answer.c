/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a daemon sends through libuserfs: the answer to a request, the bytes
 * of a content and the sizes of the file system.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>

#include "userfs-private.h"

static void userfs_reply_begin(struct userfs_reply *reply, const struct userfs_call *call);
static int userfs_reply_send(const struct userfs_session *session, const struct userfs_reply *reply);
static int userfs_reply_end(struct userfs_call *call, const struct userfs_reply *reply);
static int userfs_fill_send(struct userfs_session *session, uint64_t content, uint64_t offset, uint64_t length,
    uint64_t address);

/* The errno an answer may carry: the given one when the kernel takes it, otherwise EIO. */
int
userfs_private_error(
	int error)
{
	switch (error) {
	case EPERM:
	case ENOENT:
	case EIO:
	case EACCES:
	case EEXIST:
	case ENOTDIR:
	case EISDIR:
	case EINVAL:
	case EFBIG:
	case ENOSPC:
	case EROFS:
	case ENAMETOOLONG:
	case ENOTEMPTY:
	case EDQUOT:
	case ESTALE:
	case ENOSYS:
	case EOPNOTSUPP:
	case EBUSY:
	case ENETUNREACH:
	case EHOSTUNREACH:
	case ETIMEDOUT:
	case ECANCELED:
		return error;
	default:
		break;
	}

	/* Anything else, and success given as an error, is an I/O error. */
	return EIO;
}

/* Answers a request with an errno. */
int
userfs_answer_error(
	struct userfs_call *call,
	int error)
{
	struct userfs_reply reply;
	int status;

	if (call == NULL)
		return EINVAL;

	userfs_reply_begin(&reply, call);
	reply.error = (uint32_t)userfs_private_error(error);
	status = userfs_reply_end(call, &reply);

	/* Reports how the reply went. */
	return status;
}

/* Answers a FETCH, a MODIFY or a SYNC that succeeded. */
int
userfs_answer_done(
	struct userfs_call *call)
{
	struct userfs_reply reply;
	int status;

	if (call == NULL)
		return EINVAL;

	userfs_reply_begin(&reply, call);
	status = userfs_reply_end(call, &reply);

	/* Reports how the reply went. */
	return status;
}

/* Answers with the attributes of the node the request found, made or changed. */
int
userfs_answer_attr(
	struct userfs_call *call,
	const struct userfs_attr *attr)
{
	struct userfs_reply reply;
	int status;

	if (call == NULL)
		return EINVAL;
	if (attr == NULL) {
		(void)userfs_answer_error(call, EIO);
		return EINVAL;
	}

	userfs_reply_begin(&reply, call);
	reply.attr = *attr;
	status = userfs_reply_end(call, &reply);

	/* Reports how the reply went. */
	return status;
}

/* Answers a RENAME with the node that moved and the one that lost its name. */
int
userfs_answer_rename(
	struct userfs_call *call,
	const struct userfs_attr *moved,
	uint64_t replaced,
	uint32_t replaced_nlink)
{
	struct userfs_reply reply;
	int status;

	if (call == NULL)
		return EINVAL;
	if (moved == NULL) {
		(void)userfs_answer_error(call, EIO);
		return EINVAL;
	}

	userfs_reply_begin(&reply, call);
	reply.attr = *moved;
	reply.replaced = replaced;
	if (replaced != 0U)
		reply.replaced_nlink = replaced_nlink;
	status = userfs_reply_end(call, &reply);

	/* Reports how the reply went. */
	return status;
}

/* Answers an OPEN with the local file of the content. */
int
userfs_answer_open(
	struct userfs_call *call,
	int descriptor,
	uint32_t flags,
	const struct userfs_attr *attr)
{
	struct userfs_reply reply;
	int status;

	if (call == NULL)
		return EINVAL;
	if (attr == NULL) {
		(void)userfs_answer_error(call, EIO);
		return EINVAL;
	}

	userfs_reply_begin(&reply, call);
	reply.descriptor = descriptor;
	reply.flags = flags;
	reply.attr = *attr;
	status = userfs_reply_end(call, &reply);

	/* Reports how the reply went. */
	return status;
}

/* Answers an OPENDIR with a list, and ends the list. */
int
userfs_answer_list(
	struct userfs_call *call,
	struct userfs_list *list)
{
	struct userfs_reply reply;
	int status;

	if (call == NULL) {
		userfs_list_end(list);
		return EINVAL;
	}
	if (list == NULL) {
		(void)userfs_answer_error(call, EIO);
		return EINVAL;
	}

	/* A list that could not be written whole is not shown. */
	if (list->error != 0) {
		status = list->error;
		(void)userfs_answer_error(call, status);
		userfs_list_end(list);
		return status;
	}

	userfs_reply_begin(&reply, call);
	reply.descriptor = list->descriptor;
	status = userfs_reply_end(call, &reply);

	/* The kernel holds the file of its own once the reply is taken. */
	userfs_list_end(list);

	/* Reports how the reply went. */
	return status;
}

/* Writes bytes of a content into its local file, in pieces the kernel takes. */
int
userfs_fill(
	struct userfs_session *session,
	uint64_t content,
	uint64_t offset,
	const void *bytes,
	size_t length)
{
	const unsigned char *from;
	size_t done;
	size_t count;
	int error;

	/* An address of 0 would say the bytes are there already. */
	if (session == NULL || bytes == NULL || length == 0U)
		return EINVAL;

	from = (const unsigned char *)bytes;
	for (done = 0U; done < length; done += count) {
		count = length - done;
		if (count > USERFS_FILL_MAX)
			count = USERFS_FILL_MAX;

		error = userfs_fill_send(session, content, offset + done, count, (uint64_t)(uintptr_t)(from + done));
		if (error != 0)
			return error;
	}

	/* Succeeded: every byte was given. */
	return 0;
}

/* Says that bytes of a content are in its local file already. */
int
userfs_present(
	struct userfs_session *session,
	uint64_t content,
	uint64_t offset,
	uint64_t length)
{
	int error;

	if (session == NULL)
		return EINVAL;

	error = userfs_fill_send(session, content, offset, length, 0U);

	/* Reports how the FILL went. */
	return error;
}

/* Gives the sizes that statvfs(2) shows. */
int
userfs_space(
	struct userfs_session *session,
	const struct userfs_space *space)
{
	int status;

	if (session == NULL || space == NULL)
		return EINVAL;

	status = ioctl(session->descriptor, USERFS_IOC_SPACE, space);
	if (status != 0)
		return errno;

	/* Succeeded: the sizes are in place. */
	return 0;
}

/* Starts a reply that carries nothing. */
static void
userfs_reply_begin(
	struct userfs_reply *reply,
	const struct userfs_call *call)
{
	memset(reply, 0, sizeof(*reply));
	reply->size = (uint32_t)sizeof(*reply);
	reply->id = call->id;
	reply->descriptor = -1;
}

/* Hands one reply to the kernel. */
static int
userfs_reply_send(
	const struct userfs_session *session,
	const struct userfs_reply *reply)
{
	struct userfs_buffer buffer;
	int status;

	buffer.address = (uint64_t)(uintptr_t)reply;
	buffer.length = (uint32_t)sizeof(*reply);
	buffer.reserved = 0U;

	status = ioctl(session->descriptor, USERFS_IOC_REPLY, &buffer);
	if (status != 0)
		return errno;

	/* Succeeded: the request is answered. */
	return 0;
}

/* Sends the reply of a call and frees the call. */
static int
userfs_reply_end(
	struct userfs_call *call,
	const struct userfs_reply *reply)
{
	struct userfs_reply failure;
	int error;

	error = userfs_reply_send(call->session, reply);

	/* A refused reply leaves the request open; it is ended with EIO so that no one waits for it. */
	if (error == EINVAL || error == EBADF || error == EFAULT) {
		userfs_reply_begin(&failure, call);
		failure.error = EIO;
		(void)userfs_reply_send(call->session, &failure);
	}

	free(call);

	/* Reports how the reply went. */
	return error;
}

/* Sends one FILL. */
static int
userfs_fill_send(
	struct userfs_session *session,
	uint64_t content,
	uint64_t offset,
	uint64_t length,
	uint64_t address)
{
	struct userfs_fill fill;
	int status;

	fill.content = content;
	fill.offset = offset;
	fill.length = length;
	fill.address = address;

	status = ioctl(session->descriptor, USERFS_IOC_FILL, &fill);
	if (status != 0)
		return errno;

	/* Succeeded: the kernel took the range. */
	return 0;
}

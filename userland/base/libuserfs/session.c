/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A session of libuserfs: opening /dev/userfs and mounting it, taking one
 * request at a time, checking it and handing it to the daemon's operation.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "userfs-private.h"

/* The device every session opens. */
#define USERFS_DEVICE			"/dev/userfs"

/* How long userfs_session_open sleeps between two tries at a busy directory. */
#define USERFS_RETRY_MS			200U

static int userfs_receive(const struct userfs_session *session, union userfs_message *message, size_t *given);
static int userfs_serve_without_memory(struct userfs_session *session);
static int userfs_serve_request(struct userfs_call *call, size_t given);
static int userfs_request_valid(const union userfs_message *message, size_t given);
static int userfs_name_valid(const union userfs_message *message, uint32_t offset, uint32_t length);
static int userfs_dispatch(struct userfs_call *call);
static void userfs_notice(struct userfs_session *session, const union userfs_message *message);

/* Opens a channel and mounts it on the daemon's directory. */
int
userfs_session_open(
	const struct userfs_options *options,
	const struct userfs_operations *operations,
	void *context,
	struct userfs_session **result)
{
	struct userfs_session *session;
	struct userfs_mount mount;
	struct timespec pause;
	unsigned long tries;
	size_t length;
	int directory;
	int status;
	int error;

	if (result == NULL)
		return EINVAL;
	*result = NULL;
	if (options == NULL || operations == NULL || options->directory == NULL || options->name == NULL)
		return EINVAL;
	length = strlen(options->name);
	if (length >= sizeof(mount.name))
		return EINVAL;

	session = calloc(1U, sizeof(*session));
	if (session == NULL)
		return ENOMEM;
	session->operations = *operations;
	session->context = context;

	/* A child that inherited the channel would keep the mount alive past the daemon. */
	session->descriptor = open(USERFS_DEVICE, O_RDWR | O_CLOEXEC);
	if (session->descriptor < 0) {
		error = errno;
		free(session);
		return error;
	}

	directory = open(options->directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (directory < 0) {
		error = errno;
		(void)close(session->descriptor);
		free(session);
		return error;
	}

	/*
	 * A mount left by an earlier daemon stays busy while files opened from
	 * it are still open, so the mount is tried again for a while.
	 */
	tries = (unsigned long)options->wait_seconds * (1000U / USERFS_RETRY_MS);
	for (;;) {
		memset(&mount, 0, sizeof(mount));
		mount.version = USERFS_VERSION;
		mount.flags = options->flags;
		mount.directory = directory;
		memcpy(mount.name, options->name, length);

		error = 0;
		status = ioctl(session->descriptor, USERFS_IOC_MOUNT, &mount);
		if (status != 0)
			error = errno;
		if (error != EBUSY || tries == 0U)
			break;

		tries--;
		pause.tv_sec = 0;
		pause.tv_nsec = (long)USERFS_RETRY_MS * 1000000L;
		(void)nanosleep(&pause, NULL);
	}

	/* The mount holds the directory itself now. */
	(void)close(directory);

	if (error != 0) {
		(void)close(session->descriptor);
		free(session);
		return error;
	}

	/* Succeeded: the file system is mounted. */
	*result = session;
	return 0;
}

/* Gives the descriptor of the channel, to poll or to set O_NONBLOCK on. */
int
userfs_session_descriptor(
	const struct userfs_session *session)
{
	return session->descriptor;
}

/*
 * Takes one request and hands it to the daemon.  Reports 0 once a request or
 * a notice was taken, and otherwise why none could be.
 */
int
userfs_session_serve(
	struct userfs_session *session)
{
	struct userfs_call *call;
	size_t given;
	int error;

	if (session == NULL)
		return EINVAL;

	call = malloc(sizeof(*call));
	if (call == NULL) {
		error = userfs_serve_without_memory(session);
		return error;
	}
	call->session = session;

	error = userfs_receive(session, &call->message, &given);
	if (error != 0) {
		free(call);
		return error;
	}

	error = userfs_serve_request(call, given);

	/* Reports 0 once the request was answered or handed over. */
	return error;
}

/* Closes the channel; the kernel unmounts it unless a file of it is in use. */
void
userfs_session_close(
	struct userfs_session *session)
{
	if (session == NULL)
		return;

	(void)close(session->descriptor);
	free(session);
}

/* Takes the next record of the kernel into message. */
static int
userfs_receive(
	const struct userfs_session *session,
	union userfs_message *message,
	size_t *given)
{
	struct userfs_buffer buffer;
	int status;

	buffer.address = (uint64_t)(uintptr_t)message->bytes;
	buffer.length = (uint32_t)sizeof(message->bytes);
	buffer.reserved = 0U;

	status = ioctl(session->descriptor, USERFS_IOC_RECEIVE, &buffer);
	if (status != 0)
		return errno;

	/* A length past the buffer cannot be believed. */
	if (buffer.length > sizeof(message->bytes))
		return EIO;

	/* Reports the bytes the kernel wrote. */
	*given = buffer.length;
	return 0;
}

/*
 * Takes a request when there is no memory for its call, so that it does not
 * wait: a request is answered with EIO, and a notice is still delivered.
 */
static int
userfs_serve_without_memory(
	struct userfs_session *session)
{
	union userfs_message message;
	struct userfs_reply reply;
	struct userfs_buffer buffer;
	size_t given;
	int status;
	int valid;
	int error;

	error = userfs_receive(session, &message, &given);
	if (error != 0)
		return error;
	if (given < sizeof(message.request))
		return EIO;

	if (message.request.id == 0U || message.request.kind >= USERFS_NOTICE) {
		valid = userfs_request_valid(&message, given);
		if (valid == 0)
			userfs_notice(session, &message);
		return 0;
	}

	memset(&reply, 0, sizeof(reply));
	reply.size = (uint32_t)sizeof(reply);
	reply.error = EIO;
	reply.id = message.request.id;
	reply.descriptor = -1;

	buffer.address = (uint64_t)(uintptr_t)&reply;
	buffer.length = (uint32_t)sizeof(reply);
	buffer.reserved = 0U;
	status = ioctl(session->descriptor, USERFS_IOC_REPLY, &buffer);
	if (status != 0)
		return errno;

	/* Succeeded: the request was refused. */
	return 0;
}

/*
 * Checks a received record and hands it over.  The call is freed here or by
 * the answer of the operation, which may come later.
 */
static int
userfs_serve_request(
	struct userfs_call *call,
	size_t given)
{
	const struct userfs_request *request;
	int valid;
	int error;

	/* Without the header there is no id to answer. */
	request = &call->message.request;
	if (given < sizeof(*request)) {
		free(call);
		return EIO;
	}

	valid = userfs_request_valid(&call->message, given);

	/* A notice takes no answer; one that cannot be read is dropped. */
	if (request->id == 0U || request->kind >= USERFS_NOTICE) {
		if (valid == 0)
			userfs_notice(call->session, &call->message);
		free(call);
		return 0;
	}

	call->id = request->id;
	if (valid != 0) {
		(void)userfs_answer_error(call, EIO);
		return 0;
	}

	/* The operation may have answered and freed the call once it reports 0. */
	error = userfs_dispatch(call);
	if (error != 0)
		(void)userfs_answer_error(call, error);

	/* Succeeded: the request was handed over. */
	return 0;
}

/* Checks the lengths of a record and where its names are. */
static int
userfs_request_valid(
	const union userfs_message *message,
	size_t given)
{
	const struct userfs_request *request;
	int needs_name;
	int needs_name2;
	int error;

	request = &message->request;
	if (request->size < sizeof(*request) || request->size > given)
		return EIO;

	error = userfs_name_valid(message, request->name_offset, request->name_length);
	if (error != 0)
		return error;
	error = userfs_name_valid(message, request->name2_offset, request->name2_length);
	if (error != 0)
		return error;

	/* The operations on names must have them. */
	needs_name = 0;
	needs_name2 = 0;
	switch (request->kind) {
	case USERFS_LOOKUP:
	case USERFS_CREATE:
	case USERFS_MKDIR:
	case USERFS_UNLINK:
	case USERFS_RMDIR:
		needs_name = 1;
		break;
	case USERFS_RENAME:
		needs_name = 1;
		needs_name2 = 1;
		break;
	default:
		break;
	}
	if (needs_name != 0 && request->name_offset == 0U)
		return EIO;
	if (needs_name2 != 0 && request->name2_offset == 0U)
		return EIO;

	/* Succeeded: the record can be read. */
	return 0;
}

/*
 * Checks one name of a record: none at all, or 1 to USERFS_NAME_MAX bytes
 * without '/' or NUL, behind the header, with its NUL inside the record.
 */
static int
userfs_name_valid(
	const union userfs_message *message,
	uint32_t offset,
	uint32_t length)
{
	const unsigned char *name;
	uint32_t size;

	if (offset == 0U) {
		if (length != 0U)
			return EIO;
		return 0;
	}

	size = message->request.size;
	if (offset < sizeof(message->request) || offset >= size)
		return EIO;
	if (length == 0U || length > USERFS_NAME_MAX || length >= size - offset)
		return EIO;

	name = message->bytes + offset;
	if (name[length] != '\0')
		return EIO;
	if (memchr(name, '\0', length) != NULL || memchr(name, '/', length) != NULL)
		return EIO;

	/* Succeeded: the name is one component of a path. */
	return 0;
}

/*
 * Calls the operation of a request.  Reports 0 when the operation took the
 * call, and otherwise the errno to answer it with.
 */
static int
userfs_dispatch(
	struct userfs_call *call)
{
	const struct userfs_operations *operations;
	const struct userfs_request *request;
	const char *name;
	const char *name2;
	void *context;
	int error;

	operations = &call->session->operations;
	context = call->session->context;
	request = &call->message.request;
	name = (const char *)call->message.bytes + request->name_offset;
	name2 = (const char *)call->message.bytes + request->name2_offset;

	error = EOPNOTSUPP;
	switch (request->kind) {
	case USERFS_LOOKUP:
		if (operations->lookup != NULL)
			error = operations->lookup(context, call, request->node, name);
		break;
	case USERFS_GETATTR:
		if (operations->getattr != NULL)
			error = operations->getattr(context, call, request->node);
		break;
	case USERFS_SETATTR:
		if (operations->setattr != NULL)
			error = operations->setattr(context, call, request->node, request->flags, &request->attr);
		break;
	case USERFS_OPENDIR:
		if (operations->opendir != NULL)
			error = operations->opendir(context, call, request->node);
		break;
	case USERFS_OPEN:
		if (operations->open != NULL)
			error = operations->open(context, call, request->node, request->content, request->flags);
		break;
	case USERFS_FETCH:
		if (operations->fetch != NULL)
			error = operations->fetch(context, call, request->node, request->content, request->offset,
			    request->length);
		break;
	case USERFS_MODIFY:
		if (operations->modify != NULL)
			error = operations->modify(context, call, request->node, request->content);
		break;
	case USERFS_SYNC:
		if (operations->sync != NULL)
			error = operations->sync(context, call, request->node, request->content);
		break;
	case USERFS_CREATE:
		if (operations->create != NULL)
			error = operations->create(context, call, request->node, name, request->mode);
		break;
	case USERFS_MKDIR:
		if (operations->mkdir != NULL)
			error = operations->mkdir(context, call, request->node, name, request->mode);
		break;
	case USERFS_UNLINK:
		if (operations->unlink != NULL)
			error = operations->unlink(context, call, request->node, name);
		break;
	case USERFS_RMDIR:
		if (operations->rmdir != NULL)
			error = operations->rmdir(context, call, request->node, name);
		break;
	case USERFS_RENAME:
		if (operations->rename != NULL)
			error = operations->rename(context, call, request->node, name, request->node2, name2,
			    request->flags);
		break;
	default:
		error = ENOSYS;
		break;
	}

	/* Reports what the operation said. */
	return error;
}

/* Delivers a notice; an unknown one is dropped. */
static void
userfs_notice(
	struct userfs_session *session,
	const union userfs_message *message)
{
	const struct userfs_request *request;

	request = &message->request;
	if (request->kind != USERFS_RELEASE || session->operations.release == NULL)
		return;

	session->operations.release(session->context, request->node, request->content, request->flags, &request->attr);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake kernel of cloud-kernel-fake.h.
 *
 * Requests go into a queue which four threads serve with
 * userfs_session_serve, as the daemon's threads do.  The kernel's side of
 * each content (its file, which units are there, how the bytes looked) is
 * kept here, so that a change the daemon made behind the kernel's back shows.
 */

#include "tests/cloud-kernel-fake.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* How long an answer may take; a FETCH may make no progress for longer. */
#define FAKE_ANSWER_SECONDS	30
#define FAKE_FETCH_SECONDS	60

/* Files larger than this are not compared byte by byte at RELEASE. */
#define FAKE_SHADOW_MAX		(32U * 1024U * 1024U)

#define FAKE_THREADS		4

/*
 * One request from the kernel, until it is answered; a RELEASE notice has no
 * answer and is freed by the thread that served it.
 */
struct userfs_call {
	struct userfs_session *session;
	uint32_t kind;
	uint64_t node;
	uint64_t content;
	uint64_t offset;
	uint64_t length;
	uint32_t flags;
	char name[256];
	uint64_t node_to;		/* RENAME's folder */
	char name_to[256];
	uint64_t replaced;		/* RENAME's answer */
	int answered;
	int error;
	struct userfs_attr attr;
	int descriptor;			/* a duplicate the kernel holds, or -1 */
	uint32_t reply_flags;
	struct userfs_list *list;
	pthread_cond_t done;
	struct userfs_call *next;
};

/*
 * The list file of one directory: userfs_entry records, each followed by its
 * name.
 */
struct userfs_list {
	int descriptor;
	uint64_t length;
};

/*
 * The kernel's side of one content, from its OPEN until the last close.
 */
struct fake_content {
	uint64_t content;
	uint64_t node;
	int descriptor;
	uint64_t size;
	unsigned char *units;		/* 1: the unit is in the file */
	unsigned char *shadow;		/* what the file must hold, or NULL when too large */
	dev_t device;
	ino_t inode;
	nlink_t links;
	int present;			/* the OPEN said every byte is there */
	unsigned users;			/* handles of programs */
	int live;			/* 0: closed; the RELEASE is on its way */
	unsigned char *memory;		/* the kernel's pages once modified: the whole file */
	int modified;
	uint64_t backed;		/* the file's size as the kernel last knew it */
	int dirty;			/* memory is ahead of the file */
	struct fake_content *next;
};

/*
 * One open of a file by a program; several may share one content.
 */
struct fake_file {
	struct userfs_session *session;
	struct fake_content *content;
};

/*
 * The one mount of a session.
 */
struct userfs_session {
	struct userfs_operations operations;
	void *context;
	pthread_mutex_t lock;		/* the queue, the contents and every call's answer */
	pthread_cond_t queued;
	struct userfs_call *first;
	struct userfs_call *last;
	struct userfs_call *held_first;	/* RELEASE notices not delivered yet */
	struct userfs_call *held_last;
	int hold;
	int unused_next;		/* the next truncating OPEN's caller does not take the answer */
	uint32_t flags;			/* of the MOUNT */
	struct fake_content *contents;
	uint64_t next_content;
	int gone;
	int dead;			/* the daemon was killed: no request is sent */
	pthread_t threads[FAKE_THREADS];
	int running;
	int wake[2];			/* a byte for each request, for a daemon that polls */
	char directory[1024];		/* where it is mounted */
	struct userfs_space space;	/* as userfs_space said it last */
	struct userfs_session *next_open;	/* the list of fake_session_wait */
};

/* The sessions mounted now, for fake_session_wait, and the MOUNTs to refuse. */
static pthread_mutex_t fake_sessions_lock = PTHREAD_MUTEX_INITIALIZER;
static struct userfs_session *fake_sessions;
static unsigned fake_busy;

static void fake_violation(const char *text);
static int fake_take_unused(struct userfs_session *session);
static void fake_release_unused(struct userfs_session *session, struct fake_content *content);
static void fake_check_errno(int error);
static struct userfs_call *fake_call_new(struct userfs_session *session, uint32_t kind);
static void fake_call_free(struct userfs_call *call);
static void fake_queue(struct userfs_session *session, struct userfs_call *call);
static int fake_wait(struct userfs_call *call, int seconds);
static int fake_answer(struct userfs_call *call, int error);
static int fake_lookup_path(struct userfs_session *session, const char *path, uint64_t *node, struct userfs_attr *attr);
static void fake_snapshot(struct fake_content *content);
static int fake_removal(struct userfs_session *session, struct userfs_call *call, int folder);
static void fake_verify(struct userfs_session *session, struct fake_content *content);
static struct fake_content *fake_find_content(struct userfs_session *session, uint64_t content);
static int fake_fetch_range(struct userfs_session *session, struct fake_content *content, uint64_t offset, uint64_t length);
static int fake_modify(struct userfs_session *session, struct fake_content *content);
static int fake_resize(struct fake_content *content, uint64_t size);
static void fake_write_back(struct fake_content *content);
static int fake_simple(struct userfs_session *session, struct userfs_call *call);
static int fake_split(struct userfs_session *session, const char *path, uint64_t *directory, char name[256]);
static void *fake_serve_thread(void *argument);
static void fake_wake(struct userfs_session *session);
static void fake_unlist(struct userfs_session *session);

/*
 * Opens the session; no thread serves it until fake_run.
 */
int
userfs_session_open(
	const struct userfs_options *options,
	const struct userfs_operations *operations,
	void *context,
	struct userfs_session **result)
{
	struct userfs_session *session;
	int busy;

	/* A MOUNT the test refuses, as when an earlier daemon's files are open. */
	(void)pthread_mutex_lock(&fake_sessions_lock);
	busy = fake_busy != 0U;
	if (busy != 0)
		fake_busy--;
	(void)pthread_mutex_unlock(&fake_sessions_lock);
	if (busy != 0)
		return EBUSY;

	session = calloc(1U, sizeof(*session));
	if (session == NULL)
		return ENOMEM;
	session->operations = *operations;
	session->context = context;
	session->flags = options->flags;
	(void)pthread_mutex_init(&session->lock, NULL);
	(void)pthread_cond_init(&session->queued, NULL);
	session->next_content = 1U;
	if (pipe(session->wake) != 0 || fcntl(session->wake[1], F_SETFL, O_NONBLOCK) != 0 ||
	    fcntl(session->wake[0], F_SETFD, FD_CLOEXEC) != 0 || fcntl(session->wake[1], F_SETFD, FD_CLOEXEC) != 0)
		fake_violation("no pipe");
	(void)snprintf(session->directory, sizeof(session->directory), "%s", options->directory);

	(void)pthread_mutex_lock(&fake_sessions_lock);
	session->next_open = fake_sessions;
	fake_sessions = session;
	(void)pthread_mutex_unlock(&fake_sessions_lock);
	*result = session;
	return 0;
}

/* Readable while a request waits or the mount is gone. */
int
userfs_session_descriptor(
	const struct userfs_session *session)
{
	return session->wake[0];
}

/* Has the MOUNTs from now on refused with EBUSY, count of them. */
void
fake_busy_opens(
	unsigned count)
{
	(void)pthread_mutex_lock(&fake_sessions_lock);
	fake_busy = count;
	(void)pthread_mutex_unlock(&fake_sessions_lock);
}

/* Waits, ten seconds at most, for the session mounted on a directory. */
int
fake_session_wait(
	const char *directory,
	struct userfs_session **result)
{
	struct userfs_session *session;
	struct timespec pause;
	int tries;

	for (tries = 0; tries < 1000; tries++) {
		(void)pthread_mutex_lock(&fake_sessions_lock);
		for (session = fake_sessions; session != NULL; session = session->next_open) {
			if (strcmp(session->directory, directory) == 0)
				break;
		}
		(void)pthread_mutex_unlock(&fake_sessions_lock);
		if (session != NULL) {
			*result = session;
			return 0;
		}
		pause.tv_sec = 0;
		pause.tv_nsec = 10000000L;
		(void)nanosleep(&pause, NULL);
	}
	return ETIMEDOUT;
}

/* What userfs_space said last; zeroes before it was said. */
void
fake_space(
	struct userfs_session *session,
	struct userfs_space *space)
{
	(void)pthread_mutex_lock(&session->lock);
	*space = session->space;
	(void)pthread_mutex_unlock(&session->lock);
}

/* Takes one request and hands it to the daemon's callback. */
int
userfs_session_serve(
	struct userfs_session *session)
{
	struct userfs_call *call;
	char byte;
	int flags;
	int error;

	/* A daemon that polls has made the descriptor non-blocking: it is told EAGAIN, not made to wait. */
	flags = fcntl(session->wake[0], F_GETFL);
	(void)pthread_mutex_lock(&session->lock);
	while (session->first == NULL && session->gone == 0 && (flags & O_NONBLOCK) == 0)
		(void)pthread_cond_wait(&session->queued, &session->lock);
	call = session->first;
	if (call == NULL) {
		error = session->gone != 0 ? ENODEV : EAGAIN;
		(void)pthread_mutex_unlock(&session->lock);
		return error;
	}
	session->first = call->next;
	if (session->first == NULL)
		session->last = NULL;
	if ((flags & O_NONBLOCK) != 0 && read(session->wake[0], &byte, 1U) < 0 && errno != EAGAIN)
		fake_violation("the wake pipe cannot be read");
	(void)pthread_mutex_unlock(&session->lock);

	error = 0;
	switch (call->kind) {
	case USERFS_LOOKUP:
		error = session->operations.lookup(session->context, call, call->node, call->name);
		break;
	case USERFS_GETATTR:
		error = session->operations.getattr(session->context, call, call->node);
		break;
	case USERFS_OPENDIR:
		error = session->operations.opendir(session->context, call, call->node);
		break;
	case USERFS_OPEN:
		error = session->operations.open(session->context, call, call->node, call->content, call->flags);
		break;
	case USERFS_FETCH:
		error = session->operations.fetch(session->context, call, call->node, call->content, call->offset, call->length);
		break;
	case USERFS_MODIFY:
		error = session->operations.modify(session->context, call, call->node, call->content);
		break;
	case USERFS_SYNC:
		error = session->operations.sync(session->context, call, call->node, call->content);
		break;
	case USERFS_CREATE:
		error = session->operations.create(session->context, call, call->node, call->name, 0600U);
		break;
	case USERFS_MKDIR:
		error = session->operations.mkdir(session->context, call, call->node, call->name, 0700U);
		break;
	case USERFS_UNLINK:
		error = session->operations.unlink(session->context, call, call->node, call->name);
		break;
	case USERFS_RMDIR:
		error = session->operations.rmdir(session->context, call, call->node, call->name);
		break;
	case USERFS_RENAME:
		error = session->operations.rename(session->context, call, call->node, call->name, call->node_to, call->name_to, call->flags);
		break;
	case USERFS_SETATTR:
		error = session->operations.setattr(session->context, call, call->node, call->flags, &call->attr);
		break;
	case USERFS_RELEASE:
		session->operations.release(session->context, call->node, call->content, call->flags, &call->attr);
		fake_call_free(call);
		return 0;
	default:
		fake_violation("a request the fake does not make");
	}

	/* The library answers with the callback's errno. */
	if (error != 0)
		(void)userfs_answer_error(call, error);
	return 0;
}

/* Frees the session; every thread has returned. */
void
userfs_session_close(
	struct userfs_session *session)
{
	struct fake_content *content;

	fake_unlist(session);
	(void)close(session->wake[0]);
	(void)close(session->wake[1]);
	while (session->contents != NULL) {
		content = session->contents;
		session->contents = content->next;
		(void)close(content->descriptor);
		free(content->units);
		free(content->shadow);
		free(content->memory);
		free(content);
	}
	(void)pthread_cond_destroy(&session->queued);
	(void)pthread_mutex_destroy(&session->lock);
	free(session);
}

int
userfs_answer_error(
	struct userfs_call *call,
	int error)
{
	fake_check_errno(error);
	if (error == 0)
		fake_violation("an error answer without an error");
	return fake_answer(call, error);
}

int
userfs_answer_done(
	struct userfs_call *call)
{
	return fake_answer(call, 0);
}

int
userfs_answer_attr(
	struct userfs_call *call,
	const struct userfs_attr *attr)
{
	if (attr->node == 0U || (!S_ISREG(attr->mode) && !S_ISDIR(attr->mode)) || attr->reserved != 0U)
		fake_violation("attributes the kernel refuses");
	call->attr = *attr;
	return fake_answer(call, 0);
}

int
userfs_answer_rename(
	struct userfs_call *call,
	const struct userfs_attr *moved,
	uint64_t replaced,
	uint32_t replaced_nlink)
{
	if (moved->node == 0U || replaced_nlink != 0U)
		fake_violation("RENAME answered wrongly");
	call->attr = *moved;
	call->replaced = replaced;
	return fake_answer(call, 0);
}

int
userfs_answer_open(
	struct userfs_call *call,
	int descriptor,
	uint32_t flags,
	const struct userfs_attr *attr)
{
	struct stat info;

	if (fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode))
		fake_violation("OPEN answered with no regular file");
	if ((uint64_t)info.st_size != attr->size)
		fake_violation("OPEN's descriptor has another size than its attributes");
	if (attr->node != call->node || (flags & ~USERFS_REPLY_PRESENT) != 0U)
		fake_violation("OPEN answered for another node or with an unknown flag");
	call->attr = *attr;
	call->reply_flags = flags;
	call->descriptor = fcntl(descriptor, F_DUPFD_CLOEXEC, 3);
	if (call->descriptor < 0)
		fake_violation("the fake cannot keep the descriptor");
	return fake_answer(call, 0);
}

int
userfs_answer_list(
	struct userfs_call *call,
	struct userfs_list *list)
{
	call->list = list;
	return fake_answer(call, 0);
}

int
userfs_fill(
	struct userfs_session *session,
	uint64_t content_number,
	uint64_t offset,
	const void *bytes,
	size_t length)
{
	struct fake_content *content;
	uint64_t unit;
	ssize_t written;
	size_t done;

	if (bytes == NULL || length == 0U)
		return EINVAL;
	(void)pthread_mutex_lock(&session->lock);
	content = fake_find_content(session, content_number);
	if (content == NULL || content->live == 0) {
		(void)pthread_mutex_unlock(&session->lock);
		return ENOENT;
	}
	if (offset % USERFS_UNIT != 0U || offset > content->size || length > content->size - offset ||
	    (length % USERFS_UNIT != 0U && offset + length != content->size))
		fake_violation("FILL not on units");

	/* Units that are there are skipped, as the kernel does. */
	for (unit = offset / USERFS_UNIT; unit * USERFS_UNIT < offset + length; unit++) {
		size_t at;
		size_t count;

		if (content->units[unit] != 0)
			continue;
		at = (size_t)(unit * USERFS_UNIT - offset);
		count = length - at;
		if (count > USERFS_UNIT)
			count = USERFS_UNIT;
		for (done = 0U; done < count; done += (size_t)written) {
			written = pwrite(content->descriptor, (const unsigned char *)bytes + at + done, count - done, (off_t)(unit * USERFS_UNIT + done));
			if (written <= 0)
				fake_violation("the fake cannot write the backing");
		}
		if (content->shadow != NULL)
			memcpy(content->shadow + unit * USERFS_UNIT, (const unsigned char *)bytes + at, count);
		content->units[unit] = 1;
	}
	(void)pthread_mutex_unlock(&session->lock);
	return 0;
}

int
userfs_present(
	struct userfs_session *session,
	uint64_t content_number,
	uint64_t offset,
	uint64_t length)
{
	struct fake_content *content;
	uint64_t unit;

	(void)pthread_mutex_lock(&session->lock);
	content = fake_find_content(session, content_number);
	if (content == NULL || content->live == 0) {
		(void)pthread_mutex_unlock(&session->lock);
		return ENOENT;
	}
	for (unit = offset / USERFS_UNIT; unit * USERFS_UNIT < offset + length && unit * USERFS_UNIT < content->size; unit++)
		content->units[unit] = 1;
	fake_snapshot(content);
	(void)pthread_mutex_unlock(&session->lock);
	return 0;
}

int
userfs_space(
	struct userfs_session *session,
	const struct userfs_space *space)
{
	(void)pthread_mutex_lock(&session->lock);
	session->space = *space;
	(void)pthread_mutex_unlock(&session->lock);
	return 0;
}

int
userfs_list_begin(
	const char *directory,
	struct userfs_list **result)
{
	struct userfs_list *list;
	char path[1024];

	list = calloc(1U, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	(void)snprintf(path, sizeof(path), "%s/list.XXXXXX", directory);
	list->descriptor = mkstemp(path);
	if (list->descriptor < 0) {
		free(list);
		return errno;
	}
	(void)unlink(path);
	*result = list;
	return 0;
}

int
userfs_list_add(
	struct userfs_list *list,
	uint64_t node,
	uint32_t type,
	const char *name)
{
	unsigned char record[sizeof(struct userfs_entry) + USERFS_NAME_MAX + 9U];
	struct userfs_entry entry;
	size_t length;
	size_t size;

	length = strlen(name);
	if (length == 0U || length > USERFS_NAME_MAX)
		return ENAMETOOLONG;
	if (strchr(name, '/') != NULL || strcmp(name, ".") == 0 || strcmp(name, "..") == 0 || node == 0U)
		fake_violation("a list with a name the kernel refuses");
	if (type != S_IFREG && type != S_IFDIR)
		fake_violation("a list with a type the kernel refuses");
	size = (sizeof(entry) + length + 1U + 7U) & ~(size_t)7U;
	memset(record, 0, sizeof(record));
	entry.position = list->length;
	entry.node = node;
	entry.size = (uint32_t)size;
	entry.type = type;
	entry.name_offset = (uint32_t)sizeof(entry);
	entry.name_length = (uint32_t)length;
	memcpy(record, &entry, sizeof(entry));
	memcpy(record + sizeof(entry), name, length);
	if (pwrite(list->descriptor, record, size, (off_t)list->length) != (ssize_t)size)
		return EIO;
	list->length += size;
	return 0;
}

void
userfs_list_end(
	struct userfs_list *list)
{
	(void)close(list->descriptor);
	free(list);
}

/* Starts the four serving threads. */
void
fake_run(
	struct userfs_session *session)
{
	int index;

	for (index = 0; index < FAKE_THREADS; index++) {
		if (pthread_create(&session->threads[index], NULL, fake_serve_thread, session) != 0)
			fake_violation("no thread");
	}
	session->running = 1;
}

/* Ends the serving threads; contents still open stay the session's. */
void
fake_halt(
	struct userfs_session *session)
{
	int index;

	(void)pthread_mutex_lock(&session->lock);
	session->gone = 1;
	(void)pthread_cond_broadcast(&session->queued);
	fake_wake(session);
	(void)pthread_mutex_unlock(&session->lock);
	fake_unlist(session);
	if (session->running != 0) {
		for (index = 0; index < FAKE_THREADS; index++)
			(void)pthread_join(session->threads[index], NULL);
		session->running = 0;
	}
}

int
fake_stat(
	struct userfs_session *session,
	const char *path,
	struct userfs_attr *attr)
{
	uint64_t node;
	int error;

	error = fake_lookup_path(session, path, &node, attr);
	if (error != 0)
		return error;
	return fake_getattr(session, node, attr);
}

int
fake_getattr(
	struct userfs_session *session,
	uint64_t node,
	struct userfs_attr *attr)
{
	struct userfs_call *call;
	int error;

	call = fake_call_new(session, USERFS_GETATTR);
	call->node = node;
	fake_queue(session, call);
	error = fake_wait(call, FAKE_ANSWER_SECONDS);
	if (error == 0) {
		if (call->attr.node != node)
			fake_violation("GETATTR answered another node");
		*attr = call->attr;
	}
	fake_call_free(call);
	return error;
}

int
fake_list(
	struct userfs_session *session,
	const char *path,
	struct fake_entry **entries,
	size_t *count)
{
	struct userfs_call *call;
	struct userfs_attr attr;
	struct userfs_entry entry;
	struct fake_entry *made;
	struct fake_entry *grown;
	uint64_t node;
	uint64_t at;
	size_t used;
	size_t room;
	ssize_t got;
	int error;

	*entries = NULL;
	*count = 0U;
	error = fake_lookup_path(session, path, &node, &attr);
	if (error != 0)
		return error;
	call = fake_call_new(session, USERFS_OPENDIR);
	call->node = node;
	fake_queue(session, call);
	error = fake_wait(call, FAKE_ANSWER_SECONDS);
	if (error != 0) {
		fake_call_free(call);
		return error;
	}

	/* Reads the records of the list file. */
	made = NULL;
	used = 0U;
	room = 0U;
	for (at = 0U; at < call->list->length; at += entry.size) {
		got = pread(call->list->descriptor, &entry, sizeof(entry), (off_t)at);
		if (got != (ssize_t)sizeof(entry) || entry.position != at || entry.name_length > USERFS_NAME_MAX)
			fake_violation("a bad record in a list");
		if (used == room) {
			room = room == 0U ? 64U : room * 2U;
			grown = realloc(made, room * sizeof(*made));
			if (grown == NULL)
				fake_violation("no memory");
			made = grown;
		}
		memset(&made[used], 0, sizeof(made[used]));
		made[used].node = entry.node;
		made[used].type = entry.type;
		got = pread(call->list->descriptor, made[used].name, entry.name_length, (off_t)(at + entry.name_offset));
		if (got != (ssize_t)entry.name_length)
			fake_violation("a short name in a list");
		used++;
	}
	userfs_list_end(call->list);
	call->list = NULL;
	fake_call_free(call);
	*entries = made;
	*count = used;
	return 0;
}

int
fake_open(
	struct userfs_session *session,
	const char *path,
	uint32_t flags,
	struct fake_file **file)
{
	struct userfs_call *call;
	struct userfs_attr attr;
	struct fake_content *content;
	struct fake_content *other;
	struct fake_file *made;
	struct stat info;
	uint64_t node;
	uint64_t units;
	int error;

	*file = NULL;
	error = fake_lookup_path(session, path, &node, &attr);
	if (error != 0)
		return error;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		fake_violation("no memory");
	made->session = session;

	/* A node that is open already shares its content. */
	(void)pthread_mutex_lock(&session->lock);
	for (content = session->contents; content != NULL; content = content->next) {
		if (content->node == node && content->live != 0) {
			content->users++;
			made->content = content;
			(void)pthread_mutex_unlock(&session->lock);
			*file = made;
			/* O_TRUNC on a live content is MODIFY, then the cut. */
			if ((flags & USERFS_OPEN_TRUNCATE) != 0U) {
				error = fake_truncate(made, 0U);
				if (error != 0) {
					fake_close(made);
					*file = NULL;
					return error;
				}
			}
			return 0;
		}
	}
	call = fake_call_new(session, USERFS_OPEN);
	call->node = node;
	call->content = session->next_content++;
	call->flags = flags;
	(void)pthread_mutex_unlock(&session->lock);
	fake_queue(session, call);
	error = fake_wait(call, FAKE_ANSWER_SECONDS);
	if (error != 0) {
		fake_call_free(call);
		free(made);
		return error;
	}

	/* The kernel's side of the new content. */
	content = calloc(1U, sizeof(*content));
	if (content == NULL)
		fake_violation("no memory");
	content->content = call->content;
	content->node = node;
	content->descriptor = call->descriptor;
	call->descriptor = -1;
	content->size = call->attr.size;
	content->backed = content->size;
	content->present = (call->reply_flags & USERFS_REPLY_PRESENT) != 0U;
	content->users = 1U;
	content->live = 1;
	units = (content->size + USERFS_UNIT - 1U) / USERFS_UNIT;
	content->units = calloc(1U, (size_t)units + 1U);
	if (content->units == NULL)
		fake_violation("no memory");
	if (content->present != 0)
		memset(content->units, 1, (size_t)units);
	if (fstat(content->descriptor, &info) != 0)
		fake_violation("fstat of a content");
	content->device = info.st_dev;
	content->inode = info.st_ino;
	content->links = info.st_nlink;
	fake_snapshot(content);
	fake_call_free(call);
	/* A caller that was interrupted leaves the content to be released unused. */
	if ((flags & USERFS_OPEN_TRUNCATE) != 0U && fake_take_unused(session) != 0) {
		fake_release_unused(session, content);
		free(made);
		return EINTR;
	}
	/* The answer to a truncating OPEN counts as MODIFY. */
	if ((flags & USERFS_OPEN_TRUNCATE) != 0U) {
		if (content->size != 0U)
			fake_violation("an OPEN that truncates answered with bytes");
		content->modified = 1;
		content->memory = calloc(1U, 1U);
		if (content->memory == NULL)
			fake_violation("no memory");
	}

	/* One backing file for one live content. */
	(void)pthread_mutex_lock(&session->lock);
	for (other = session->contents; other != NULL; other = other->next) {
		if (other->live != 0 && other->device == content->device && other->inode == content->inode)
			fake_violation("one file given to two live contents");
	}
	content->next = session->contents;
	session->contents = content;
	(void)pthread_mutex_unlock(&session->lock);
	made->content = content;
	*file = made;
	return 0;
}

int
fake_read(
	struct fake_file *file,
	uint64_t offset,
	void *bytes,
	size_t length,
	size_t *got)
{
	struct fake_content *content;
	size_t done;
	ssize_t part;
	int error;

	*got = 0U;
	content = file->content;
	if (offset >= content->size)
		return 0;
	if (length > content->size - offset)
		length = (size_t)(content->size - offset);
	if (length == 0U)
		return 0;
	if (content->modified != 0) {
		memcpy(bytes, content->memory + offset, length);
		*got = length;
		return 0;
	}

	error = fake_fetch_range(file->session, content, offset, length);
	if (error != 0)
		return error;
	for (done = 0U; done < length; done += (size_t)part) {
		part = pread(content->descriptor, (unsigned char *)bytes + done, length - done, (off_t)(offset + done));
		if (part <= 0)
			return EIO;
	}
	*got = length;
	return 0;
}

int
fake_write(
	struct fake_file *file,
	uint64_t offset,
	const void *bytes,
	size_t length)
{
	struct fake_content *content;
	int error;

	content = file->content;
	error = fake_modify(file->session, content);
	if (error != 0)
		return error;
	if (offset + length > content->size) {
		error = fake_resize(content, offset + length);
		if (error != 0)
			return error;
	}
	if (length != 0U)
		memcpy(content->memory + offset, bytes, length);
	content->dirty = 1;
	return 0;
}

int
fake_truncate(
	struct fake_file *file,
	uint64_t size)
{
	int error;

	error = fake_modify(file->session, file->content);
	if (error != 0)
		return error;
	error = fake_resize(file->content, size);
	if (error != 0)
		return error;
	file->content->dirty = 1;
	return 0;
}

void
fake_flush(
	struct fake_file *file)
{
	fake_write_back(file->content);
}

int
fake_sync(
	struct fake_file *file)
{
	struct userfs_call *call;

	fake_write_back(file->content);
	/* As the kernel: every fsync of a writable mount is asked, changed or not. */
	if ((file->session->flags & USERFS_MOUNT_READONLY) != 0U)
		return 0;
	if (file->session->dead != 0)
		return 0;
	call = fake_call_new(file->session, USERFS_SYNC);
	call->node = file->content->node;
	call->content = file->content->content;
	return fake_simple(file->session, call);
}

int
fake_create(
	struct userfs_session *session,
	const char *path,
	struct fake_file **file)
{
	struct userfs_call *call;
	uint64_t directory;
	char name[256];
	int error;

	*file = NULL;
	error = fake_split(session, path, &directory, name);
	if (error != 0)
		return error;
	call = fake_call_new(session, USERFS_CREATE);
	call->node = directory;
	memcpy(call->name, name, sizeof(call->name));
	error = fake_simple(session, call);
	if (error != 0)
		return error;
	return fake_open(session, path, 0U, file);
}

/* The answer to UNLINK or RMDIR names the node whose name went. */
static int
fake_removal(
	struct userfs_session *session,
	struct userfs_call *call,
	int folder)
{
	int error;

	fake_queue(session, call);
	error = fake_wait(call, FAKE_ANSWER_SECONDS);
	if (error == 0 && (call->attr.node == USERFS_ROOT_NODE || call->attr.node == 0ULL ||
	    (S_ISDIR(call->attr.mode) != 0) != (folder != 0)))
		fake_violation("a removal answered with another node");
	fake_call_free(call);
	return error;
}

int
fake_mkdir(
	struct userfs_session *session,
	const char *path)
{
	struct userfs_call *call;
	uint64_t directory;
	char name[256];
	int error;

	error = fake_split(session, path, &directory, name);
	if (error != 0)
		return error;
	call = fake_call_new(session, USERFS_MKDIR);
	call->node = directory;
	memcpy(call->name, name, sizeof(call->name));
	return fake_simple(session, call);
}

int
fake_unlink(
	struct userfs_session *session,
	const char *path)
{
	struct userfs_call *call;
	uint64_t directory;
	char name[256];
	int error;

	error = fake_split(session, path, &directory, name);
	if (error != 0)
		return error;
	call = fake_call_new(session, USERFS_UNLINK);
	call->node = directory;
	memcpy(call->name, name, sizeof(call->name));
	return fake_removal(session, call, 0);
}

int
fake_rmdir(
	struct userfs_session *session,
	const char *path)
{
	struct userfs_call *call;
	uint64_t directory;
	char name[256];
	int error;

	error = fake_split(session, path, &directory, name);
	if (error != 0)
		return error;
	call = fake_call_new(session, USERFS_RMDIR);
	call->node = directory;
	memcpy(call->name, name, sizeof(call->name));
	return fake_removal(session, call, 1);
}

int
fake_rename(
	struct userfs_session *session,
	const char *from,
	const char *to,
	uint32_t flags,
	uint64_t *replaced)
{
	struct userfs_call *call;
	uint64_t directory;
	uint64_t directory_to;
	char name[256];
	char name_to[256];
	int error;

	if (replaced != NULL)
		*replaced = 0U;
	error = fake_split(session, from, &directory, name);
	if (error != 0)
		return error;
	error = fake_split(session, to, &directory_to, name_to);
	if (error != 0)
		return error;
	call = fake_call_new(session, USERFS_RENAME);
	call->node = directory;
	memcpy(call->name, name, sizeof(call->name));
	call->node_to = directory_to;
	memcpy(call->name_to, name_to, sizeof(call->name_to));
	call->flags = flags;
	fake_queue(session, call);
	error = fake_wait(call, FAKE_ANSWER_SECONDS);
	if (error == 0 && replaced != NULL)
		*replaced = call->replaced;
	fake_call_free(call);
	return error;
}

int
fake_set_time(
	struct userfs_session *session,
	const char *path,
	int64_t modified)
{
	struct userfs_call *call;
	struct userfs_attr attr;
	uint64_t node;
	int error;

	error = fake_lookup_path(session, path, &node, &attr);
	if (error != 0)
		return error;
	call = fake_call_new(session, USERFS_SETATTR);
	call->node = node;
	call->flags = USERFS_SET_MTIME;
	call->attr.node = node;
	call->attr.mtime = modified;
	return fake_simple(session, call);
}

void
fake_kill(
	struct userfs_session *session)
{
	(void)pthread_mutex_lock(&session->lock);
	session->dead = 1;
	(void)pthread_mutex_unlock(&session->lock);
	fake_halt(session);
}

void
fake_close(
	struct fake_file *file)
{
	struct userfs_session *session;
	struct fake_content *content;
	struct userfs_call *call;
	struct stat info;

	session = file->session;
	content = file->content;
	free(file);

	(void)pthread_mutex_lock(&session->lock);
	content->users--;
	if (content->users != 0U) {
		(void)pthread_mutex_unlock(&session->lock);
		return;
	}

	/* The last close: what the daemon did to the file is checked, then RELEASE. */
	if (session->dead == 0)
		fake_verify(session, content);
	fake_write_back(content);
	content->live = 0;
	call = fake_call_new(session, USERFS_RELEASE);
	call->node = content->node;
	call->content = content->content;
	call->attr.node = content->node;
	call->attr.size = content->size;
	if (fstat(content->descriptor, &info) != 0)
		fake_violation("fstat of a content at its close");
	call->attr.mtime = (int64_t)info.st_mtime;
	call->flags = content->modified != 0 ? USERFS_RELEASE_MODIFIED : 0U;
	if (session->dead != 0) {
		(void)pthread_mutex_unlock(&session->lock);
		fake_call_free(call);
		return;
	}
	if (session->hold != 0) {
		if (session->held_last != NULL)
			session->held_last->next = call;
		else
			session->held_first = call;
		session->held_last = call;
		(void)pthread_mutex_unlock(&session->lock);
		return;
	}
	(void)pthread_mutex_unlock(&session->lock);
	fake_queue(session, call);
}

uint64_t
fake_node(
	const struct fake_file *file)
{
	return file->content->node;
}

uint64_t
fake_content(
	const struct fake_file *file)
{
	return file->content->content;
}

uint64_t
fake_size(
	const struct fake_file *file)
{
	return file->content->size;
}

int
fake_descriptor(
	const struct fake_file *file)
{
	return file->content->descriptor;
}

int
fake_present(
	const struct fake_file *file)
{
	return file->content->present;
}

uint32_t
fake_mount_flags(
	struct userfs_session *session)
{
	return session->flags;
}

void
fake_unused_next(
	struct userfs_session *session)
{
	(void)pthread_mutex_lock(&session->lock);
	session->unused_next = 1;
	(void)pthread_mutex_unlock(&session->lock);
}

/* Takes the order of fake_unused_next; 1 when it was given. */
static int
fake_take_unused(
	struct userfs_session *session)
{
	int given;

	(void)pthread_mutex_lock(&session->lock);
	given = session->unused_next;
	session->unused_next = 0;
	(void)pthread_mutex_unlock(&session->lock);
	return given;
}

/* Releases a content that no program took, as the kernel does, and forgets it. */
static void
fake_release_unused(
	struct userfs_session *session,
	struct fake_content *content)
{
	struct userfs_call *call;

	call = fake_call_new(session, USERFS_RELEASE);
	call->node = content->node;
	call->content = content->content;
	call->flags = USERFS_RELEASE_UNUSED;
	(void)close(content->descriptor);
	free(content->shadow);
	free(content->units);
	free(content);
	fake_queue(session, call);
}

void
fake_hold_releases(
	struct userfs_session *session)
{
	(void)pthread_mutex_lock(&session->lock);
	session->hold = 1;
	(void)pthread_mutex_unlock(&session->lock);
}

void
fake_deliver_releases(
	struct userfs_session *session)
{
	struct userfs_call *call;
	struct userfs_call *next;

	(void)pthread_mutex_lock(&session->lock);
	call = session->held_first;
	session->held_first = NULL;
	session->held_last = NULL;
	session->hold = 0;
	(void)pthread_mutex_unlock(&session->lock);
	for (; call != NULL; call = next) {
		next = call->next;
		call->next = NULL;
		fake_queue(session, call);
	}
}

/* Ends the test: the daemon broke a promise. */
static void
fake_violation(
	const char *text)
{
	fprintf(stderr, "kernel: violation: %s\n", text);
	exit(1);
}

/* The errnos the kernel takes from a daemon. */
static void
fake_check_errno(
	int error)
{
	static const int allowed[] = {
		0, EPERM, ENOENT, EIO, EACCES, EEXIST, ENOTDIR, EISDIR, EINVAL, EFBIG, ENOSPC, EROFS,
		ENAMETOOLONG, ENOTEMPTY, EDQUOT, ESTALE, ENOSYS, EOPNOTSUPP, EBUSY, ENETUNREACH,
		EHOSTUNREACH, ETIMEDOUT, ECANCELED
	};
	size_t index;

	for (index = 0U; index < sizeof(allowed) / sizeof(allowed[0]); index++) {
		if (allowed[index] == error)
			return;
	}
	fake_violation("an errno a daemon may not answer");
}

static struct userfs_call *
fake_call_new(
	struct userfs_session *session,
	uint32_t kind)
{
	struct userfs_call *call;
	pthread_condattr_t clock;

	call = calloc(1U, sizeof(*call));
	if (call == NULL)
		fake_violation("no memory");
	call->session = session;
	call->kind = kind;
	call->descriptor = -1;
	(void)pthread_condattr_init(&clock);
	(void)pthread_condattr_setclock(&clock, CLOCK_MONOTONIC);
	(void)pthread_cond_init(&call->done, &clock);
	(void)pthread_condattr_destroy(&clock);
	return call;
}

static void
fake_call_free(
	struct userfs_call *call)
{
	if (call->descriptor >= 0)
		(void)close(call->descriptor);
	if (call->list != NULL)
		userfs_list_end(call->list);
	(void)pthread_cond_destroy(&call->done);
	free(call);
}

static void
fake_queue(
	struct userfs_session *session,
	struct userfs_call *call)
{
	(void)pthread_mutex_lock(&session->lock);
	call->next = NULL;
	if (session->last != NULL)
		session->last->next = call;
	else
		session->first = call;
	session->last = call;
	(void)pthread_cond_signal(&session->queued);
	fake_wake(session);
	(void)pthread_mutex_unlock(&session->lock);
}

/* Waits for the answer; no answer in time breaks the test. */
static int
fake_wait(
	struct userfs_call *call,
	int seconds)
{
	struct userfs_session *session;
	struct timespec until;
	int error;

	session = call->session;
	(void)clock_gettime(CLOCK_MONOTONIC, &until);
	until.tv_sec += seconds;
	(void)pthread_mutex_lock(&session->lock);
	while (call->answered == 0) {
		if (pthread_cond_timedwait(&call->done, &session->lock, &until) == ETIMEDOUT && call->answered == 0)
			fake_violation("no answer in time");
	}
	error = call->error;
	(void)pthread_mutex_unlock(&session->lock);
	return error;
}

static int
fake_answer(
	struct userfs_call *call,
	int error)
{
	struct userfs_session *session;

	session = call->session;
	(void)pthread_mutex_lock(&session->lock);
	if (call->answered != 0)
		fake_violation("a call answered twice");
	call->error = error;
	call->answered = 1;
	(void)pthread_cond_signal(&call->done);
	(void)pthread_mutex_unlock(&session->lock);
	return 0;
}

/* Walks a path from the top, one LOOKUP for each name. */
static int
fake_lookup_path(
	struct userfs_session *session,
	const char *path,
	uint64_t *node,
	struct userfs_attr *attr)
{
	struct userfs_call *call;
	const char *end;
	uint64_t current;
	size_t length;
	int error;

	current = USERFS_ROOT_NODE;
	memset(attr, 0, sizeof(*attr));
	while (*path != '\0') {
		end = strchr(path, '/');
		length = end != NULL ? (size_t)(end - path) : strlen(path);
		call = fake_call_new(session, USERFS_LOOKUP);
		call->node = current;
		if (length >= sizeof(call->name))
			fake_violation("a name too long for the fake");
		memcpy(call->name, path, length);
		fake_queue(session, call);
		error = fake_wait(call, FAKE_ANSWER_SECONDS);
		if (error == 0) {
			current = call->attr.node;
			*attr = call->attr;
		}
		fake_call_free(call);
		if (error != 0)
			return error;
		path += length;
		if (*path == '/')
			path++;
	}
	*node = current;
	return 0;
}

/* Keeps a copy of how the file looks now, when it is small enough. */
static void
fake_snapshot(
	struct fake_content *content)
{
	size_t done;
	ssize_t got;

	if (content->backed > FAKE_SHADOW_MAX)
		return;
	if (content->shadow == NULL) {
		content->shadow = malloc((size_t)content->backed + 1U);
		if (content->shadow == NULL)
			fake_violation("no memory");
	}
	for (done = 0U; done < content->backed; done += (size_t)got) {
		got = pread(content->descriptor, content->shadow + done, (size_t)content->backed - done, (off_t)done);
		if (got <= 0)
			fake_violation("a backing shorter than its size");
	}
}

/* The file holds what the kernel was told, and its links are as at OPEN. */
static void
fake_verify(
	struct userfs_session *session,
	struct fake_content *content)
{
	unsigned char *now;
	struct stat info;
	size_t done;
	ssize_t got;

	(void)session;
	if (fstat(content->descriptor, &info) != 0 || (uint64_t)info.st_size != content->backed)
		fake_violation("a backing changed its size");
	if (info.st_nlink != content->links && info.st_nlink != 0U)
		fake_violation("a backing gained or lost a link before RELEASE");
	if (content->shadow == NULL)
		return;
	now = malloc((size_t)content->backed + 1U);
	if (now == NULL)
		fake_violation("no memory");
	for (done = 0U; done < content->backed; done += (size_t)got) {
		got = pread(content->descriptor, now + done, (size_t)content->backed - done, (off_t)done);
		if (got <= 0)
			fake_violation("a backing shorter than its size");
	}
	if (memcmp(now, content->shadow, (size_t)content->backed) != 0)
		fake_violation("a backing changed other than by FILL");
	free(now);
}

/* Asks for each run of units of a range that is missing, until none is. */
static int
fake_fetch_range(
	struct userfs_session *session,
	struct fake_content *content,
	uint64_t offset,
	uint64_t length)
{
	struct userfs_call *call;
	uint64_t unit;
	uint64_t last;
	uint64_t run;
	int error;

	if (length == 0U)
		return 0;
	last = (offset + length - 1U) / USERFS_UNIT;
	for (;;) {
		(void)pthread_mutex_lock(&session->lock);
		for (unit = offset / USERFS_UNIT; unit <= last; unit++) {
			if (content->units[unit] == 0)
				break;
		}
		for (run = unit; run <= last && content->units[run] == 0; run++)
			;
		(void)pthread_mutex_unlock(&session->lock);
		if (unit > last)
			break;
		if (session->dead != 0)
			return EIO;
		call = fake_call_new(session, USERFS_FETCH);
		call->node = content->node;
		call->content = content->content;
		call->offset = unit * USERFS_UNIT;
		call->length = (run - unit) * USERFS_UNIT;
		if (call->offset + call->length > content->size)
			call->length = content->size - call->offset;
		fake_queue(session, call);
		error = fake_wait(call, FAKE_FETCH_SECONDS);
		fake_call_free(call);
		if (error != 0)
			return error;
		(void)pthread_mutex_lock(&session->lock);
		for (; unit < run; unit++) {
			if (content->units[unit] == 0)
				fake_violation("a FETCH answered done without its bytes");
		}
		(void)pthread_mutex_unlock(&session->lock);
	}
	return 0;
}

/* The first change: every unit is brought, then MODIFY; the pages take over. */
static int
fake_modify(
	struct userfs_session *session,
	struct fake_content *content)
{
	struct userfs_call *call;
	size_t done;
	ssize_t got;
	int error;

	/* The kernel refuses a write on a read-only mount before it asks. */
	if ((session->flags & USERFS_MOUNT_READONLY) != 0U)
		return EROFS;
	if (content->modified != 0)
		return 0;
	error = fake_fetch_range(session, content, 0U, content->size);
	if (error != 0)
		return error;
	if (session->dead != 0)
		return EIO;
	call = fake_call_new(session, USERFS_MODIFY);
	call->node = content->node;
	call->content = content->content;
	error = fake_simple(session, call);
	if (error != 0)
		return error;
	content->memory = malloc((size_t)content->size + 1U);
	if (content->memory == NULL)
		fake_violation("no memory");
	for (done = 0U; done < content->size; done += (size_t)got) {
		got = pread(content->descriptor, content->memory + done, (size_t)content->size - done, (off_t)done);
		if (got <= 0)
			fake_violation("a backing shorter than its size");
	}
	content->modified = 1;
	return 0;
}

/* The pages at another size, the new bytes zero. */
static int
fake_resize(
	struct fake_content *content,
	uint64_t size)
{
	unsigned char *grown;

	grown = realloc(content->memory, (size_t)size + 1U);
	if (grown == NULL)
		return ENOMEM;
	content->memory = grown;
	if (size > content->size)
		memset(grown + content->size, 0, (size_t)(size - content->size));
	content->size = size;
	return 0;
}

/* The pages go to the file, which then is what the kernel last knew of it. */
static void
fake_write_back(
	struct fake_content *content)
{
	size_t done;
	ssize_t written;

	if (content->dirty == 0)
		return;
	for (done = 0U; done < content->size; done += (size_t)written) {
		written = pwrite(content->descriptor, content->memory + done, (size_t)content->size - done, (off_t)done);
		if (written <= 0)
			fake_violation("the fake cannot write back");
	}
	if (ftruncate(content->descriptor, (off_t)content->size) != 0)
		fake_violation("the fake cannot cut the file");
	free(content->shadow);
	content->shadow = NULL;
	content->backed = content->size;
	fake_snapshot(content);
	content->dirty = 0;
}

/* Sends a call and frees it. */
static int
fake_simple(
	struct userfs_session *session,
	struct userfs_call *call)
{
	int error;

	fake_queue(session, call);
	error = fake_wait(call, FAKE_ANSWER_SECONDS);
	fake_call_free(call);
	return error;
}

/* The folder of a path and its last name. */
static int
fake_split(
	struct userfs_session *session,
	const char *path,
	uint64_t *directory,
	char name[256])
{
	struct userfs_attr attr;
	char folder[512];
	const char *slash;

	slash = strrchr(path, '/');
	if (slash == NULL) {
		*directory = USERFS_ROOT_NODE;
		(void)snprintf(name, 256U, "%s", path);
		return 0;
	}
	(void)snprintf(folder, sizeof(folder), "%.*s", (int)(slash - path), path);
	(void)snprintf(name, 256U, "%s", slash + 1);
	return fake_lookup_path(session, folder, directory, &attr);
}

static struct fake_content *
fake_find_content(
	struct userfs_session *session,
	uint64_t content_number)
{
	struct fake_content *content;

	for (content = session->contents; content != NULL; content = content->next) {
		if (content->content == content_number)
			return content;
	}
	return NULL;
}

/* A byte in the pipe; a full one is readable already. */
static void
fake_wake(
	struct userfs_session *session)
{
	if (write(session->wake[1], "w", 1U) < 0 && errno != EAGAIN)
		fake_violation("the wake pipe cannot be written");
}

/* Takes a session that is gone out of fake_session_wait's list. */
static void
fake_unlist(
	struct userfs_session *session)
{
	struct userfs_session **link;

	(void)pthread_mutex_lock(&fake_sessions_lock);
	for (link = &fake_sessions; *link != NULL && *link != session; link = &(*link)->next_open)
		;
	if (*link != NULL)
		*link = session->next_open;
	(void)pthread_mutex_unlock(&fake_sessions_lock);
}

static void *
fake_serve_thread(
	void *argument)
{
	struct userfs_session *session;

	session = argument;
	while (userfs_session_serve(session) == 0)
		;
	return NULL;
}

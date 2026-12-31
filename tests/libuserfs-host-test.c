/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs libuserfs against a kernel played by the test: ioctl, open, nanosleep,
 * malloc, calloc and write are wrapped by the linker.  Records of every kind
 * are handed to the library, and the arguments its operations get and the
 * bytes of its replies are checked, with the kernel's own checks of a reply
 * and of a directory's records.
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "kern/fs/userfs-check.h"
#include "userland/base/libuserfs/userfs.h"

#define RECORD_ROOM		(USERFS_MESSAGE_MAX + 64U)
#define QUEUE_MAX		8U
#define REPLY_MAX		64U
#define LIST_ROOM		(128U * 1024U)

#define CHECK(expr)		check_cond((expr) != 0, #expr, __LINE__)
#define CHECK_EQ(a, b)		check_eq((uint64_t)(a), (uint64_t)(b), #a " == " #b, __LINE__)

int __real_ioctl(int descriptor, unsigned long request, ...);
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
ssize_t __real_write(int descriptor, const void *buffer, size_t length);
int __wrap_ioctl(int descriptor, unsigned long request, ...);
int __wrap_open(const char *path, int flags, ...);
int __wrap_nanosleep(const struct timespec *request, struct timespec *remain);
void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t count, size_t size);
ssize_t __wrap_write(int descriptor, const void *buffer, size_t length);

/* One record the kernel gives. */
struct record {
	unsigned char bytes[RECORD_ROOM];
	uint32_t given;
};

/* What an operation was called with. */
struct seen {
	const char *operation;
	uint64_t node;
	uint64_t node2;
	uint64_t content;
	uint64_t offset;
	uint64_t length;
	uint32_t flags;
	uint32_t mode;
	char name[USERFS_NAME_MAX + 1U];
	char name2[USERFS_NAME_MAX + 1U];
	struct userfs_attr attr;
	struct userfs_call *call;
};

enum behaviour {
	ANSWER,				/* the operation answers as its kind asks */
	RETURN,				/* it returns behaviour_error */
	KEEP				/* it keeps the call for later */
};

static unsigned test_checks;
static unsigned test_failures;

static int channel_fd = -1;
static int channel_flags;
static unsigned mount_calls;
static int mount_errors[64];
static struct userfs_mount mount_seen;
static int mount_directory_ok;
static unsigned sleep_calls;
static long sleep_nsec;
static struct record queue[QUEUE_MAX];
static unsigned queue_head;
static unsigned queue_tail;
static int receive_error;
static struct userfs_reply replies[REPLY_MAX];
static unsigned reply_count;
static int reply_fail_next;
static uint32_t kind_of_id[REPLY_MAX * 4U];
static struct userfs_fill fills[16];
static unsigned fill_count;
static unsigned fill_fail_at;
static struct userfs_space space_seen;
static unsigned fail_malloc;
static unsigned fail_calloc;
static int write_fail_fd = -1;
static unsigned char list_bytes[LIST_ROOM];
static size_t list_length;

static enum behaviour behaviour;
static int behaviour_error;
static struct seen seen;
static unsigned operation_calls;

static void
check_cond(
	int cond,
	const char *expr,
	int line)
{
	test_checks++;
	if (cond == 0) {
		test_failures++;
		printf("FAIL tests/libuserfs-host-test.c:%d: %s\n", line, expr);
	}
}

static void
check_eq(
	uint64_t actual,
	uint64_t expected,
	const char *expr,
	int line)
{
	test_checks++;
	if (actual != expected) {
		test_failures++;
		printf("FAIL tests/libuserfs-host-test.c:%d: %s (got %llu, expected %llu)\n", line, expr,
		    (unsigned long long)actual, (unsigned long long)expected);
	}
}

/*
 * The kernel.
 */

int
__wrap_open(
	const char *path,
	int flags,
	...)
{
	va_list arguments;
	mode_t mode;

	mode = 0;
	if ((flags & O_CREAT) != 0) {
		va_start(arguments, flags);
		mode = (mode_t)va_arg(arguments, int);
		va_end(arguments);
	}
	if (strcmp(path, "/dev/userfs") == 0) {
		channel_flags = flags;
		channel_fd = openat(AT_FDCWD, "/dev/null", O_RDWR);
		return channel_fd;
	}
	return openat(AT_FDCWD, path, flags, mode);
}

static int
kernel_receive(
	struct userfs_buffer *buffer)
{
	struct record *record;

	if (receive_error != 0) {
		errno = receive_error;
		return -1;
	}
	if (queue_head == queue_tail) {
		errno = EAGAIN;
		return -1;
	}
	CHECK_EQ(buffer->length, USERFS_MESSAGE_MAX);
	CHECK_EQ(buffer->reserved, 0U);
	record = &queue[queue_head++ % QUEUE_MAX];
	memcpy((void *)(uintptr_t)buffer->address, record->bytes,
	    record->given < USERFS_MESSAGE_MAX ? record->given : USERFS_MESSAGE_MAX);
	buffer->length = record->given;
	return 0;
}

static int
kernel_reply(
	const struct userfs_buffer *buffer)
{
	struct userfs_reply *reply;
	ssize_t got;
	int error;

	CHECK_EQ(buffer->length, sizeof(*reply));
	CHECK_EQ(buffer->reserved, 0U);
	if (reply_count >= REPLY_MAX) {
		errno = EINVAL;
		return -1;
	}
	reply = &replies[reply_count++];
	memcpy(reply, (const void *)(uintptr_t)buffer->address, sizeof(*reply));

	/* The list is read while the reply holds its descriptor, as the kernel takes it then. */
	list_length = 0U;
	if (reply->descriptor >= 0 && kind_of_id[reply->id] == USERFS_OPENDIR) {
		got = pread(reply->descriptor, list_bytes, sizeof(list_bytes), 0);
		if (got > 0)
			list_length = (size_t)got;
	}

	if (reply_fail_next != 0) {
		error = reply_fail_next;
		reply_fail_next = 0;
		errno = error;
		return -1;
	}
	return 0;
}

int
__wrap_ioctl(
	int descriptor,
	unsigned long request,
	...)
{
	va_list arguments;
	void *argument;
	struct userfs_fill *fill;
	struct userfs_mount *mount;
	struct stat status;
	int error;

	va_start(arguments, request);
	argument = va_arg(arguments, void *);
	va_end(arguments);
	CHECK_EQ(descriptor, channel_fd);

	if (request == USERFS_IOC_MOUNT) {
		mount = argument;
		mount_seen = *mount;
		mount_directory_ok = fstat(mount->directory, &status) == 0 && S_ISDIR(status.st_mode);
		error = mount_errors[mount_calls < 64U ? mount_calls : 63U];
		mount_calls++;
		if (error != 0) {
			errno = error;
			return -1;
		}
		return 0;
	}
	if (request == USERFS_IOC_RECEIVE)
		return kernel_receive(argument);
	if (request == USERFS_IOC_REPLY)
		return kernel_reply(argument);
	if (request == USERFS_IOC_FILL) {
		fill = argument;
		if (fill_count < 16U)
			fills[fill_count] = *fill;
		fill_count++;
		if (fill_fail_at != 0U && fill_count == fill_fail_at) {
			errno = ENOSPC;
			return -1;
		}
		return 0;
	}
	if (request == USERFS_IOC_SPACE) {
		space_seen = *(const struct userfs_space *)argument;
		return 0;
	}
	errno = ENOTTY;
	return -1;
}

int
__wrap_nanosleep(
	const struct timespec *request,
	struct timespec *remain)
{
	(void)remain;
	sleep_calls++;
	sleep_nsec = request->tv_sec * 1000000000L + request->tv_nsec;
	return 0;
}

void *
__wrap_malloc(
	size_t size)
{
	if (fail_malloc != 0U && --fail_malloc == 0U) {
		errno = ENOMEM;
		return NULL;
	}
	return __real_malloc(size);
}

void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	if (fail_calloc != 0U && --fail_calloc == 0U) {
		errno = ENOMEM;
		return NULL;
	}
	return __real_calloc(count, size);
}

ssize_t
__wrap_write(
	int descriptor,
	const void *buffer,
	size_t length)
{
	if (descriptor == write_fail_fd) {
		errno = ENOSPC;
		return -1;
	}
	return __real_write(descriptor, buffer, length);
}

/*
 * Records.
 */

/* Queues a record; a name of NULL leaves it out. */
static struct userfs_request *
queue_record(
	uint32_t kind,
	uint64_t id,
	uint64_t node,
	const char *name,
	const char *name2)
{
	struct record *record;
	struct userfs_request *request;
	size_t size;
	size_t length;

	record = &queue[queue_tail++ % QUEUE_MAX];
	memset(record, 0, sizeof(*record));
	request = (struct userfs_request *)(void *)record->bytes;
	request->kind = kind;
	request->id = id;
	request->node = node;
	size = sizeof(*request);
	if (name != NULL) {
		length = strlen(name);
		request->name_offset = (uint32_t)size;
		request->name_length = (uint32_t)length;
		memcpy(record->bytes + size, name, length + 1U);
		size += length + 1U;
	}
	if (name2 != NULL) {
		length = strlen(name2);
		request->name2_offset = (uint32_t)size;
		request->name2_length = (uint32_t)length;
		memcpy(record->bytes + size, name2, length + 1U);
		size += length + 1U;
	}
	request->size = (uint32_t)size;
	record->given = (uint32_t)size;
	if (id < sizeof(kind_of_id) / sizeof(kind_of_id[0]))
		kind_of_id[id] = kind;
	return request;
}

static struct record *
last_record(void)
{
	return &queue[(queue_tail - 1U) % QUEUE_MAX];
}

static struct userfs_attr
good_attr(
	uint64_t node)
{
	struct userfs_attr attr;

	memset(&attr, 0, sizeof(attr));
	attr.node = node;
	attr.size = 123456U;
	attr.blocks = 242U;
	attr.atime = -5;
	attr.mtime = 1234567890;
	attr.ctime = 3000000000LL;
	attr.atime_nsec = 1U;
	attr.mtime_nsec = 999999999U;
	attr.ctime_nsec = 500U;
	attr.mode = 0100644U;
	attr.nlink = 1U;
	return attr;
}

/*
 * The daemon.
 */

static void
note(
	const char *operation,
	struct userfs_call *call,
	uint64_t node,
	const char *name)
{
	operation_calls++;
	memset(&seen, 0, sizeof(seen));
	seen.operation = operation;
	seen.call = call;
	seen.node = node;
	if (name != NULL)
		(void)snprintf(seen.name, sizeof(seen.name), "%s", name);
}

static int
act(
	struct userfs_call *call)
{
	struct userfs_attr attr;
	struct userfs_list *list;
	int descriptor;

	if (behaviour == RETURN)
		return behaviour_error;
	if (behaviour == KEEP)
		return 0;

	attr = good_attr(seen.node);
	if (strcmp(seen.operation, "fetch") == 0 || strcmp(seen.operation, "modify") == 0 ||
	    strcmp(seen.operation, "sync") == 0) {
		CHECK_EQ(userfs_answer_done(call), 0);
	} else if (strcmp(seen.operation, "opendir") == 0) {
		CHECK_EQ(userfs_list_begin(getenv("TMPDIR"), &list), 0);
		CHECK_EQ(userfs_list_add(list, 7U, S_IFREG, "file"), 0);
		CHECK_EQ(userfs_list_add(list, 8U, S_IFDIR, "directory"), 0);
		CHECK_EQ(userfs_answer_list(call, list), 0);
	} else if (strcmp(seen.operation, "open") == 0) {
		descriptor = openat(AT_FDCWD, "/dev/null", O_RDWR);
		CHECK_EQ(userfs_answer_open(call, descriptor, USERFS_REPLY_PRESENT, &attr), 0);
		(void)close(descriptor);
	} else if (strcmp(seen.operation, "rename") == 0) {
		CHECK_EQ(userfs_answer_rename(call, &attr, 99U, 2U), 0);
	} else {
		CHECK_EQ(userfs_answer_attr(call, &attr), 0);
	}
	return 0;
}

static int
op_lookup(void *context, struct userfs_call *call, uint64_t directory, const char *name)
{
	CHECK(context == &seen);
	note("lookup", call, directory, name);
	return act(call);
}

static int
op_getattr(void *context, struct userfs_call *call, uint64_t node)
{
	(void)context;
	note("getattr", call, node, NULL);
	return act(call);
}

static int
op_setattr(void *context, struct userfs_call *call, uint64_t node, uint32_t flags, const struct userfs_attr *attr)
{
	(void)context;
	note("setattr", call, node, NULL);
	seen.flags = flags;
	seen.attr = *attr;
	return act(call);
}

static int
op_opendir(void *context, struct userfs_call *call, uint64_t node)
{
	(void)context;
	note("opendir", call, node, NULL);
	return act(call);
}

static int
op_open(void *context, struct userfs_call *call, uint64_t node, uint64_t content, uint32_t flags)
{
	(void)context;
	note("open", call, node, NULL);
	seen.content = content;
	seen.flags = flags;
	return act(call);
}

static int
op_fetch(void *context, struct userfs_call *call, uint64_t node, uint64_t content, uint64_t offset, uint64_t length)
{
	(void)context;
	note("fetch", call, node, NULL);
	seen.content = content;
	seen.offset = offset;
	seen.length = length;
	return act(call);
}

static int
op_modify(void *context, struct userfs_call *call, uint64_t node, uint64_t content)
{
	(void)context;
	note("modify", call, node, NULL);
	seen.content = content;
	return act(call);
}

static int
op_sync(void *context, struct userfs_call *call, uint64_t node, uint64_t content)
{
	(void)context;
	note("sync", call, node, NULL);
	seen.content = content;
	return act(call);
}

static int
op_create(void *context, struct userfs_call *call, uint64_t directory, const char *name, uint32_t mode)
{
	(void)context;
	note("create", call, directory, name);
	seen.mode = mode;
	return act(call);
}

static int
op_mkdir(void *context, struct userfs_call *call, uint64_t directory, const char *name, uint32_t mode)
{
	(void)context;
	note("mkdir", call, directory, name);
	seen.mode = mode;
	return act(call);
}

static int
op_unlink(void *context, struct userfs_call *call, uint64_t directory, const char *name)
{
	(void)context;
	note("unlink", call, directory, name);
	return act(call);
}

static int
op_rmdir(void *context, struct userfs_call *call, uint64_t directory, const char *name)
{
	(void)context;
	note("rmdir", call, directory, name);
	return act(call);
}

static int
op_rename(void *context, struct userfs_call *call, uint64_t from, const char *name, uint64_t to, const char *new_name,
    uint32_t flags)
{
	(void)context;
	note("rename", call, from, name);
	seen.node2 = to;
	(void)snprintf(seen.name2, sizeof(seen.name2), "%s", new_name);
	seen.flags = flags;
	return act(call);
}

static void
op_release(void *context, uint64_t node, uint64_t content, uint32_t flags, const struct userfs_attr *attr)
{
	(void)context;
	note("release", NULL, node, NULL);
	seen.content = content;
	seen.flags = flags;
	seen.attr = *attr;
}

static const struct userfs_operations all_operations = {
	op_lookup, op_getattr, op_setattr, op_opendir, op_open, op_fetch, op_modify, op_sync,
	op_create, op_mkdir, op_unlink, op_rmdir, op_rename, op_release
};

static const struct userfs_operations no_operations;

/*
 * The tests.
 */

static void
reset(void)
{
	queue_head = 0U;
	queue_tail = 0U;
	reply_count = 0U;
	operation_calls = 0U;
	behaviour = ANSWER;
	behaviour_error = 0;
	receive_error = 0;
	reply_fail_next = 0;
	memset(replies, 0, sizeof(replies));
}

static struct userfs_session *
open_session(
	const struct userfs_operations *operations,
	unsigned wait_seconds)
{
	struct userfs_options options;
	struct userfs_session *session;
	int error;

	memset(&options, 0, sizeof(options));
	options.directory = getenv("TMPDIR");
	options.name = "test";
	options.flags = USERFS_MOUNT_READONLY;
	options.wait_seconds = wait_seconds;
	session = NULL;
	mount_calls = 0U;
	sleep_calls = 0U;
	error = userfs_session_open(&options, operations, &seen, &session);
	CHECK_EQ(error, 0);
	return session;
}

/* Checks that a reply is well formed for its request's kind, as the kernel does. */
static void
check_reply(
	const struct userfs_reply *reply,
	uint64_t id,
	uint32_t kind,
	uint32_t error)
{
	CHECK_EQ(reply->size, sizeof(*reply));
	CHECK_EQ(reply->id, id);
	CHECK_EQ(reply->error, error);
	CHECK_EQ(reply->reserved, 0U);
	CHECK_EQ(reply->reserved2, 0U);
	if (kind >= USERFS_LOOKUP && kind <= USERFS_RENAME)
		CHECK_EQ(userfs_check_reply(reply, sizeof(*reply), kind), 0);
	if (error != 0U)
		CHECK_EQ(reply->descriptor, -1);
}

static void
test_open(void)
{
	struct userfs_options options;
	struct userfs_session *session;
	unsigned i;
	int descriptor;

	memset(mount_errors, 0, sizeof(mount_errors));
	session = open_session(&all_operations, 0U);
	CHECK(session != NULL);
	CHECK_EQ(mount_calls, 1U);
	CHECK_EQ(mount_seen.version, USERFS_VERSION);
	CHECK_EQ(mount_seen.flags, USERFS_MOUNT_READONLY);
	CHECK_EQ(mount_seen.reserved, 0U);
	CHECK_EQ(mount_seen.features, 0U);
	CHECK(strcmp(mount_seen.name, "test") == 0);
	for (i = 0U; i < 5U; i++)
		CHECK_EQ(mount_seen.reserved2[i], 0U);
	CHECK_EQ(mount_directory_ok, 1);
	CHECK((channel_flags & O_CLOEXEC) != 0);
	CHECK((channel_flags & O_ACCMODE) == O_RDWR);
	CHECK_EQ(userfs_session_descriptor(session), channel_fd);
	CHECK_EQ(userfs_check_mount(&mount_seen), 0);
	descriptor = channel_fd;
	userfs_session_close(session);
	CHECK(fcntl(descriptor, F_GETFD) < 0);
	userfs_session_close(NULL);

	/* A busy directory is tried every 200 ms for as long as asked. */
	for (i = 0U; i < 64U; i++)
		mount_errors[i] = EBUSY;
	memset(&options, 0, sizeof(options));
	options.directory = getenv("TMPDIR");
	options.name = "test";
	options.wait_seconds = 1U;
	mount_calls = 0U;
	sleep_calls = 0U;
	CHECK_EQ(userfs_session_open(&options, &all_operations, NULL, &session), EBUSY);
	CHECK(session == NULL);
	CHECK_EQ(mount_calls, 6U);
	CHECK_EQ(sleep_calls, 5U);
	CHECK_EQ(sleep_nsec, 200000000L);

	/* It succeeds once the old mount is free. */
	mount_errors[3] = 0;
	options.wait_seconds = 10U;
	mount_calls = 0U;
	sleep_calls = 0U;
	CHECK_EQ(userfs_session_open(&options, &all_operations, NULL, &session), 0);
	CHECK_EQ(mount_calls, 4U);
	CHECK_EQ(sleep_calls, 3U);
	userfs_session_close(session);

	/* No waiting, and other errors are reported at once. */
	options.wait_seconds = 0U;
	mount_errors[0] = EBUSY;
	mount_calls = 0U;
	CHECK_EQ(userfs_session_open(&options, &all_operations, NULL, &session), EBUSY);
	CHECK_EQ(mount_calls, 1U);
	mount_errors[0] = EPROTONOSUPPORT;
	options.wait_seconds = 5U;
	mount_calls = 0U;
	descriptor = 0;
	CHECK_EQ(userfs_session_open(&options, &all_operations, NULL, &session), EPROTONOSUPPORT);
	CHECK_EQ(mount_calls, 1U);
	CHECK(fcntl(channel_fd, F_GETFD) < 0);
	mount_errors[0] = 0;

	/* Bad options and a directory that is not there never reach MOUNT. */
	mount_calls = 0U;
	options.name = "0123456789012345678901234567890123";
	CHECK_EQ(userfs_session_open(&options, &all_operations, NULL, &session), EINVAL);
	options.name = "test";
	options.directory = "/no/such/directory";
	CHECK_EQ(userfs_session_open(&options, &all_operations, NULL, &session), ENOENT);
	CHECK(fcntl(channel_fd, F_GETFD) < 0);
	options.directory = NULL;
	CHECK_EQ(userfs_session_open(&options, &all_operations, NULL, &session), EINVAL);
	CHECK_EQ(userfs_session_open(NULL, &all_operations, NULL, &session), EINVAL);
	options.directory = getenv("TMPDIR");
	CHECK_EQ(userfs_session_open(&options, NULL, NULL, &session), EINVAL);
	fail_calloc = 1U;
	CHECK_EQ(userfs_session_open(&options, &all_operations, NULL, &session), ENOMEM);
	CHECK_EQ(mount_calls, 0U);
	(void)descriptor;
}

/* Every kind reaches its operation with its arguments, and its answer is well formed. */
static void
test_kinds(void)
{
	struct userfs_session *session;
	struct userfs_request *request;
	struct userfs_attr attr;
	const struct userfs_entry *entry;
	const char *name;
	size_t position;

	session = open_session(&all_operations, 0U);
	reset();

	(void)queue_record(USERFS_LOOKUP, 1U, 10U, "hello", NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.operation, "lookup") == 0);
	CHECK_EQ(seen.node, 10U);
	CHECK(strcmp(seen.name, "hello") == 0);
	CHECK_EQ(reply_count, 1U);
	check_reply(&replies[0], 1U, USERFS_LOOKUP, 0U);
	attr = good_attr(10U);
	CHECK(memcmp(&replies[0].attr, &attr, sizeof(attr)) == 0);
	CHECK_EQ(userfs_check_attr(&replies[0].attr, 10U), 0);

	(void)queue_record(USERFS_LOOKUP, 2U, 10U, "..", NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.name, "..") == 0);

	(void)queue_record(USERFS_GETATTR, 3U, 11U, NULL, NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.operation, "getattr") == 0);
	CHECK_EQ(seen.node, 11U);
	check_reply(&replies[2], 3U, USERFS_GETATTR, 0U);

	request = queue_record(USERFS_SETATTR, 4U, 12U, NULL, NULL);
	request->flags = USERFS_SET_MODE | USERFS_SET_MTIME;
	request->attr = good_attr(12U);
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.operation, "setattr") == 0);
	CHECK_EQ(seen.flags, USERFS_SET_MODE | USERFS_SET_MTIME);
	CHECK_EQ(seen.attr.mtime, 1234567890);
	CHECK_EQ(seen.attr.mode, 0100644U);
	check_reply(&replies[3], 4U, USERFS_SETATTR, 0U);

	(void)queue_record(USERFS_OPENDIR, 5U, 13U, NULL, NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.operation, "opendir") == 0);
	check_reply(&replies[4], 5U, USERFS_OPENDIR, 0U);
	CHECK(replies[4].descriptor >= 0);
	CHECK(fcntl(replies[4].descriptor, F_GETFD) < 0);
	position = 0U;
	CHECK_EQ(userfs_check_entry(list_bytes, list_length, 0U, &entry, &name), 0);
	CHECK_EQ(entry->node, 7U);
	CHECK_EQ(entry->type, S_IFREG);
	CHECK(strncmp(name, "file", entry->name_length) == 0);
	position = entry->size;
	CHECK_EQ(userfs_check_entry(list_bytes + position, list_length - position, position, &entry, &name), 0);
	CHECK_EQ(entry->node, 8U);
	CHECK_EQ(entry->type, S_IFDIR);
	CHECK_EQ(position + entry->size, list_length);

	request = queue_record(USERFS_OPEN, 6U, 14U, NULL, NULL);
	request->content = 77U;
	request->flags = USERFS_OPEN_TRUNCATE;
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.operation, "open") == 0);
	CHECK_EQ(seen.content, 77U);
	CHECK_EQ(seen.flags, USERFS_OPEN_TRUNCATE);
	check_reply(&replies[5], 6U, USERFS_OPEN, 0U);
	CHECK(replies[5].descriptor >= 0);
	CHECK_EQ(replies[5].flags, USERFS_REPLY_PRESENT);

	request = queue_record(USERFS_FETCH, 7U, 15U, NULL, NULL);
	request->content = 78U;
	request->offset = 3U * 65536ULL;
	request->length = (1ULL << 33);
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.operation, "fetch") == 0);
	CHECK_EQ(seen.content, 78U);
	CHECK_EQ(seen.offset, 3U * 65536ULL);
	CHECK_EQ(seen.length, 1ULL << 33);
	check_reply(&replies[6], 7U, USERFS_FETCH, 0U);

	request = queue_record(USERFS_MODIFY, 8U, 16U, NULL, NULL);
	request->content = 79U;
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.operation, "modify") == 0);
	CHECK_EQ(seen.content, 79U);
	check_reply(&replies[7], 8U, USERFS_MODIFY, 0U);

	request = queue_record(USERFS_SYNC, 9U, 17U, NULL, NULL);
	request->content = 80U;
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.operation, "sync") == 0);
	CHECK_EQ(seen.content, 80U);
	check_reply(&replies[8], 9U, USERFS_SYNC, 0U);

	request = queue_record(USERFS_CREATE, 10U, 18U, "new", NULL);
	request->mode = 0640U;
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.operation, "create") == 0);
	CHECK(strcmp(seen.name, "new") == 0);
	CHECK_EQ(seen.mode, 0640U);
	check_reply(&replies[9], 10U, USERFS_CREATE, 0U);

	request = queue_record(USERFS_MKDIR, 11U, 19U, "made", NULL);
	request->mode = 0750U;
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.operation, "mkdir") == 0);
	CHECK_EQ(seen.mode, 0750U);
	check_reply(&replies[10], 11U, USERFS_MKDIR, 0U);

	(void)queue_record(USERFS_UNLINK, 12U, 20U, "old", NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.operation, "unlink") == 0);
	CHECK(strcmp(seen.name, "old") == 0);
	check_reply(&replies[11], 12U, USERFS_UNLINK, 0U);

	(void)queue_record(USERFS_RMDIR, 13U, 21U, "empty", NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.operation, "rmdir") == 0);
	check_reply(&replies[12], 13U, USERFS_RMDIR, 0U);

	request = queue_record(USERFS_RENAME, 14U, 22U, "from", "to");
	request->node2 = 23U;
	request->flags = USERFS_RENAME_NOREPLACE;
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.operation, "rename") == 0);
	CHECK(strcmp(seen.name, "from") == 0);
	CHECK(strcmp(seen.name2, "to") == 0);
	CHECK_EQ(seen.node2, 23U);
	CHECK_EQ(seen.flags, USERFS_RENAME_NOREPLACE);
	check_reply(&replies[13], 14U, USERFS_RENAME, 0U);
	CHECK_EQ(replies[13].replaced, 99U);
	CHECK_EQ(replies[13].replaced_nlink, 2U);

	/* A RELEASE is a notice: it is delivered and not answered. */
	request = queue_record(USERFS_RELEASE, 0U, 24U, NULL, NULL);
	request->content = 81U;
	request->flags = USERFS_RELEASE_MODIFIED;
	request->attr.node = 24U;
	request->attr.size = 4096U;
	request->attr.mtime = 42;
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.operation, "release") == 0);
	CHECK_EQ(seen.node, 24U);
	CHECK_EQ(seen.content, 81U);
	CHECK_EQ(seen.flags, USERFS_RELEASE_MODIFIED);
	CHECK_EQ(seen.attr.size, 4096U);
	CHECK_EQ(seen.attr.mtime, 42);
	CHECK_EQ(reply_count, 14U);
	CHECK_EQ(operation_calls, 15U);

	userfs_session_close(session);
}

/* A missing operation and the errnos an operation returns. */
static void
test_errors(void)
{
	static const int listed[] = { EPERM, ENOENT, EIO, EACCES, EEXIST, ENOTDIR, EISDIR, EINVAL, EFBIG, ENOSPC, EROFS,
				      ENAMETOOLONG, ENOTEMPTY, EDQUOT, ESTALE, ENOSYS, EOPNOTSUPP, EBUSY, ENETUNREACH,
				      EHOSTUNREACH, ETIMEDOUT, ECANCELED };
	static const int unlisted[] = { ENOMEM, EAGAIN, EINTR, EPIPE, EBADF, EFAULT, 12345, -1 };
	struct userfs_session *session;
	uint32_t kind;
	unsigned i;

	session = open_session(&no_operations, 0U);
	reset();
	for (kind = USERFS_LOOKUP; kind <= USERFS_RENAME; kind++) {
		reply_count = 0U;
		(void)queue_record(kind, kind, 1U, "a", "b");
		CHECK_EQ(userfs_session_serve(session), 0);
		CHECK_EQ(reply_count, 1U);
		check_reply(&replies[0], kind, kind, EOPNOTSUPP);
	}
	(void)queue_record(USERFS_RELEASE, 0U, 1U, NULL, NULL);
	reply_count = 0U;
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK_EQ(reply_count, 0U);
	userfs_session_close(session);

	session = open_session(&all_operations, 0U);
	reset();
	behaviour = RETURN;
	for (i = 0U; i < sizeof(listed) / sizeof(listed[0]); i++) {
		reply_count = 0U;
		behaviour_error = listed[i];
		(void)queue_record(USERFS_GETATTR, 30U, 1U, NULL, NULL);
		CHECK_EQ(userfs_session_serve(session), 0);
		CHECK_EQ(reply_count, 1U);
		check_reply(&replies[0], 30U, USERFS_GETATTR, (uint32_t)listed[i]);
		CHECK_EQ(userfs_check_error(replies[0].error), listed[i] == ENOSYS ? EOPNOTSUPP : listed[i]);
	}
	for (i = 0U; i < sizeof(unlisted) / sizeof(unlisted[0]); i++) {
		reply_count = 0U;
		behaviour_error = unlisted[i];
		(void)queue_record(USERFS_GETATTR, 31U, 1U, NULL, NULL);
		CHECK_EQ(userfs_session_serve(session), 0);
		check_reply(&replies[0], 31U, USERFS_GETATTR, EIO);
	}

	/* An unknown request is ENOSYS; an unknown notice is dropped. */
	behaviour = ANSWER;
	operation_calls = 0U;
	reply_count = 0U;
	(void)queue_record(20U, 32U, 1U, NULL, NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	check_reply(&replies[0], 32U, 20U, ENOSYS);
	(void)queue_record(USERFS_NOTICE + 7U, 0U, 1U, NULL, NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK_EQ(reply_count, 1U);
	CHECK_EQ(operation_calls, 0U);

	/* Failures to receive are reported. */
	receive_error = EINTR;
	CHECK_EQ(userfs_session_serve(session), EINTR);
	receive_error = ENODEV;
	CHECK_EQ(userfs_session_serve(session), ENODEV);
	receive_error = 0;
	CHECK_EQ(userfs_session_serve(session), EAGAIN);
	CHECK_EQ(userfs_session_serve(NULL), EINVAL);
	userfs_session_close(session);
}

enum breakage {
	SHORT_SIZE,
	LONG_SIZE,
	NAME_IN_HEADER,
	NAME_PAST_END,
	NAME_TOO_LONG_FOR_RECORD,
	NAME_NOT_ENDED,
	NAME_WITH_NUL,
	NAME_WITH_SLASH,
	LENGTH_WITHOUT_NAME,
	NAME_OF_256,
	NAME_EMPTY,
	BREAKAGES
};

static void
break_record(
	struct record *record,
	enum breakage breakage)
{
	struct userfs_request *request;
	unsigned i;

	request = (struct userfs_request *)(void *)record->bytes;
	switch (breakage) {
	case SHORT_SIZE:
		request->size = sizeof(*request) - 8U;
		break;
	case LONG_SIZE:
		request->size = record->given + 1U;
		break;
	case NAME_IN_HEADER:
		request->name_offset = 8U;
		break;
	case NAME_PAST_END:
		request->name_offset = request->size;
		break;
	case NAME_TOO_LONG_FOR_RECORD:
		request->name_length = request->size - request->name_offset;
		break;
	case NAME_NOT_ENDED:
		record->bytes[request->name_offset + request->name_length] = 'x';
		break;
	case NAME_WITH_NUL:
		record->bytes[request->name_offset + 1U] = '\0';
		break;
	case NAME_WITH_SLASH:
		record->bytes[request->name_offset + 1U] = '/';
		break;
	case LENGTH_WITHOUT_NAME:
		request->name_offset = 0U;
		break;
	case NAME_OF_256:
		for (i = 0U; i < 256U; i++)
			record->bytes[sizeof(*request) + i] = 'n';
		record->bytes[sizeof(*request) + 256U] = '\0';
		request->name_offset = sizeof(*request);
		request->name_length = 256U;
		request->size = (uint32_t)sizeof(*request) + 257U;
		record->given = request->size;
		break;
	case NAME_EMPTY:
		request->name_length = 0U;
		break;
	default:
		break;
	}
}

/* Broken records are answered with EIO and reach no operation. */
static void
test_broken(void)
{
	struct userfs_session *session;
	struct userfs_request *request;
	unsigned breakage;

	session = open_session(&all_operations, 0U);
	reset();

	for (breakage = 0U; breakage < BREAKAGES; breakage++) {
		reply_count = 0U;
		operation_calls = 0U;
		(void)queue_record(USERFS_LOOKUP, 40U, 1U, "abc", NULL);
		break_record(last_record(), (enum breakage)breakage);
		CHECK_EQ(userfs_session_serve(session), 0);
		CHECK_EQ(reply_count, 1U);
		check_reply(&replies[0], 40U, USERFS_LOOKUP, EIO);
		CHECK_EQ(operation_calls, 0U);

		/* A broken notice is dropped. */
		reply_count = 0U;
		(void)queue_record(USERFS_RELEASE, 0U, 1U, "abc", NULL);
		break_record(last_record(), (enum breakage)breakage);
		CHECK_EQ(userfs_session_serve(session), 0);
		CHECK_EQ(reply_count, 0U);
		CHECK_EQ(operation_calls, 0U);
	}

	/* The operations on names need them. */
	reply_count = 0U;
	(void)queue_record(USERFS_LOOKUP, 41U, 1U, NULL, NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	check_reply(&replies[0], 41U, USERFS_LOOKUP, EIO);
	(void)queue_record(USERFS_RENAME, 42U, 1U, "only", NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	check_reply(&replies[1], 42U, USERFS_RENAME, EIO);
	CHECK_EQ(operation_calls, 0U);

	/* A name of 255 bytes is fine, and so is a record longer than its names. */
	{
		char name[256];

		memset(name, 'n', 255U);
		name[255] = '\0';
		(void)queue_record(USERFS_LOOKUP, 43U, 1U, name, NULL);
		CHECK_EQ(userfs_session_serve(session), 0);
		CHECK_EQ(strlen(seen.name), 255U);
	}
	request = queue_record(USERFS_LOOKUP, 44U, 1U, "abc", NULL);
	request->size += 40U;
	last_record()->given = request->size;
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK(strcmp(seen.name, "abc") == 0);

	/* Without a whole header there is nothing to answer. */
	reply_count = 0U;
	(void)queue_record(USERFS_GETATTR, 45U, 1U, NULL, NULL);
	last_record()->given = 16U;
	CHECK_EQ(userfs_session_serve(session), EIO);
	CHECK_EQ(reply_count, 0U);

	userfs_session_close(session);
}

static struct userfs_call *kept_first;
static struct userfs_call *kept_second;

static void *
answer_later(
	void *argument)
{
	struct userfs_attr attr;

	(void)argument;
	attr = good_attr(2U);
	CHECK_EQ(userfs_answer_attr(kept_second, &attr), 0);
	CHECK_EQ(userfs_answer_error(kept_first, ENETUNREACH), 0);
	return NULL;
}

/* Calls kept and answered later, from another thread and out of order; refused replies. */
static void
test_later(void)
{
	struct userfs_session *session;
	struct userfs_attr attr;
	pthread_t thread;

	session = open_session(&all_operations, 0U);
	reset();
	behaviour = KEEP;

	(void)queue_record(USERFS_GETATTR, 50U, 1U, NULL, NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	kept_first = seen.call;
	(void)queue_record(USERFS_GETATTR, 51U, 2U, NULL, NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	kept_second = seen.call;
	CHECK_EQ(reply_count, 0U);
	CHECK_EQ(pthread_create(&thread, NULL, answer_later, NULL), 0);
	CHECK_EQ(pthread_join(thread, NULL), 0);
	CHECK_EQ(reply_count, 2U);
	check_reply(&replies[0], 51U, USERFS_GETATTR, 0U);
	check_reply(&replies[1], 50U, USERFS_GETATTR, ENETUNREACH);

	/* A refused reply is followed by EIO, and the call ends either way. */
	reply_count = 0U;
	(void)queue_record(USERFS_OPEN, 52U, 1U, NULL, NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	attr = good_attr(1U);
	reply_fail_next = EBADF;
	CHECK_EQ(userfs_answer_open(seen.call, 1000, 0U, &attr), EBADF);
	CHECK_EQ(reply_count, 2U);
	check_reply(&replies[1], 52U, USERFS_OPEN, EIO);

	/* A request the kernel no longer knows gets nothing more. */
	reply_count = 0U;
	(void)queue_record(USERFS_SYNC, 53U, 1U, NULL, NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	reply_fail_next = ENOENT;
	CHECK_EQ(userfs_answer_done(seen.call), ENOENT);
	CHECK_EQ(reply_count, 1U);

	/* Answers without what they need end the call with EIO. */
	reply_count = 0U;
	(void)queue_record(USERFS_GETATTR, 54U, 1U, NULL, NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK_EQ(userfs_answer_attr(seen.call, NULL), EINVAL);
	check_reply(&replies[0], 54U, USERFS_GETATTR, EIO);
	(void)queue_record(USERFS_OPENDIR, 55U, 1U, NULL, NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK_EQ(userfs_answer_list(seen.call, NULL), EINVAL);
	check_reply(&replies[1], 55U, USERFS_OPENDIR, EIO);
	(void)queue_record(USERFS_GETATTR, 56U, 1U, NULL, NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK_EQ(userfs_answer_error(seen.call, 0), 0);
	check_reply(&replies[2], 56U, USERFS_GETATTR, EIO);
	(void)queue_record(USERFS_RENAME, 57U, 1U, "a", "b");
	CHECK_EQ(userfs_session_serve(session), 0);
	attr = good_attr(3U);
	CHECK_EQ(userfs_answer_rename(seen.call, &attr, 0U, 5U), 0);
	check_reply(&replies[3], 57U, USERFS_RENAME, 0U);
	CHECK_EQ(replies[3].replaced_nlink, 0U);
	CHECK_EQ(userfs_answer_error(NULL, EIO), EINVAL);
	CHECK_EQ(userfs_answer_done(NULL), EINVAL);

	userfs_session_close(session);
}

/* With no memory for the call, a request is refused at once and a RELEASE still arrives. */
static void
test_no_memory(void)
{
	struct userfs_session *session;

	session = open_session(&all_operations, 0U);
	reset();

	(void)queue_record(USERFS_GETATTR, 60U, 1U, NULL, NULL);
	fail_malloc = 1U;
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK_EQ(operation_calls, 0U);
	check_reply(&replies[0], 60U, USERFS_GETATTR, EIO);

	(void)queue_record(USERFS_RELEASE, 0U, 61U, NULL, NULL);
	fail_malloc = 1U;
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK_EQ(operation_calls, 1U);
	CHECK_EQ(seen.node, 61U);
	CHECK_EQ(reply_count, 1U);

	fail_malloc = 1U;
	CHECK_EQ(userfs_session_serve(session), EAGAIN);
	userfs_session_close(session);
}

static unsigned char fill_bytes[10U * 1024U * 1024U + 100U];

static void
test_fill_and_space(void)
{
	static const uint64_t lengths[] = { USERFS_FILL_MAX, USERFS_FILL_MAX, 2U * 1024U * 1024U + 100U };
	struct userfs_session *session;
	struct userfs_space space;
	uint64_t offset;
	unsigned i;

	session = open_session(&all_operations, 0U);
	reset();

	fill_count = 0U;
	CHECK_EQ(userfs_fill(session, 5U, 65536U, fill_bytes, sizeof(fill_bytes)), 0);
	CHECK_EQ(fill_count, 3U);
	offset = 0U;
	for (i = 0U; i < 3U; i++) {
		CHECK_EQ(fills[i].content, 5U);
		CHECK_EQ(fills[i].offset, 65536U + offset);
		CHECK_EQ(fills[i].length, lengths[i]);
		CHECK_EQ(fills[i].address, (uint64_t)(uintptr_t)(fill_bytes + offset));
		offset += lengths[i];
	}

	fill_count = 0U;
	fill_fail_at = 2U;
	CHECK_EQ(userfs_fill(session, 5U, 0U, fill_bytes, sizeof(fill_bytes)), ENOSPC);
	CHECK_EQ(fill_count, 2U);
	fill_fail_at = 0U;

	fill_count = 0U;
	CHECK_EQ(userfs_fill(session, 5U, 0U, fill_bytes, 0U), EINVAL);
	CHECK_EQ(userfs_fill(session, 5U, 0U, NULL, 65536U), EINVAL);
	CHECK_EQ(fill_count, 0U);

	CHECK_EQ(userfs_present(session, 6U, 0U, 1ULL << 32), 0);
	CHECK_EQ(fill_count, 1U);
	CHECK_EQ(fills[0].content, 6U);
	CHECK_EQ(fills[0].length, 1ULL << 32);
	CHECK_EQ(fills[0].address, 0U);

	memset(&space, 0, sizeof(space));
	space.block_size = 65536U;
	space.blocks = 100U;
	space.blocks_free = 50U;
	CHECK_EQ(userfs_space(session, &space), 0);
	CHECK(memcmp(&space_seen, &space, sizeof(space)) == 0);
	CHECK_EQ(userfs_space(session, NULL), EINVAL);
	userfs_session_close(session);
}

static void
test_lists(void)
{
	struct userfs_session *session;
	struct userfs_list *list;
	const struct userfs_entry *entry;
	const char *name;
	char text[300];
	size_t position;
	unsigned count;
	unsigned i;
	unsigned bad;

	session = open_session(&all_operations, 0U);
	reset();
	behaviour = KEEP;

	CHECK_EQ(userfs_list_begin(getenv("TMPDIR"), &list), 0);
	CHECK_EQ(userfs_list_add(list, 0U, S_IFREG, "a"), EINVAL);
	CHECK_EQ(userfs_list_add(list, 1U, S_IFCHR, "a"), EINVAL);
	CHECK_EQ(userfs_list_add(list, 1U, S_IFREG, ""), EINVAL);
	CHECK_EQ(userfs_list_add(list, 1U, S_IFREG, "."), EINVAL);
	CHECK_EQ(userfs_list_add(list, 1U, S_IFREG, ".."), EINVAL);
	CHECK_EQ(userfs_list_add(list, 1U, S_IFREG, "a/b"), EINVAL);
	memset(text, 'x', 256U);
	text[256] = '\0';
	CHECK_EQ(userfs_list_add(list, 1U, S_IFREG, text), EINVAL);
	CHECK_EQ(userfs_list_add(NULL, 1U, S_IFREG, "a"), EINVAL);

	/* A thousand names of every length up to 255, which the kernel's check reads back. */
	for (i = 0U; i < 1000U; i++) {
		(void)snprintf(text, sizeof(text), "%u", i);
		if (i < 255U) {
			memset(text, 'y', i + 1U);
			text[i + 1U] = '\0';
		}
		CHECK_EQ(userfs_list_add(list, i + 2U, i % 2U == 0U ? S_IFREG : S_IFDIR, text), 0);
	}
	(void)queue_record(USERFS_OPENDIR, 70U, 1U, NULL, NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	CHECK_EQ(userfs_answer_list(seen.call, list), 0);
	check_reply(&replies[0], 70U, USERFS_OPENDIR, 0U);
	CHECK(list_length < sizeof(list_bytes));

	position = 0U;
	count = 0U;
	bad = 0U;
	while (position < list_length) {
		if (userfs_check_entry(list_bytes + position, list_length - position, position, &entry, &name) != 0 ||
		    entry->node != count + 2U) {
			bad++;
			break;
		}
		position += entry->size;
		count++;
	}
	CHECK_EQ(bad, 0U);
	CHECK_EQ(count, 1000U);
	CHECK_EQ(position, list_length);

	/* A list that could not be written whole is answered with why. */
	reply_count = 0U;
	CHECK_EQ(userfs_list_begin(getenv("TMPDIR"), &list), 0);
	CHECK_EQ(userfs_list_add(list, 2U, S_IFREG, "first"), 0);
	(void)queue_record(USERFS_OPENDIR, 71U, 1U, NULL, NULL);
	CHECK_EQ(userfs_session_serve(session), 0);
	for (i = 3U; i < 64U; i++) {
		write_fail_fd = (int)i;
		if (userfs_list_add(list, 3U, S_IFREG, "second") != 0)
			break;
	}
	write_fail_fd = -1;
	CHECK_EQ(userfs_list_add(list, 4U, S_IFREG, "third"), ENOSPC);
	CHECK_EQ(userfs_answer_list(seen.call, list), ENOSPC);
	check_reply(&replies[0], 71U, USERFS_OPENDIR, ENOSPC);

	CHECK_EQ(userfs_list_begin("/no/such/directory", &list), ENOENT);
	CHECK(list == NULL);
	CHECK_EQ(userfs_list_begin(NULL, &list), EINVAL);
	fail_calloc = 1U;
	CHECK_EQ(userfs_list_begin(getenv("TMPDIR"), &list), ENOMEM);
	userfs_list_end(NULL);
	userfs_session_close(session);
}

int
main(void)
{
	CHECK(getenv("TMPDIR") != NULL);
	if (getenv("TMPDIR") == NULL)
		return 1;

	test_open();
	test_kinds();
	test_errors();
	test_broken();
	test_later();
	test_no_memory();
	test_fill_and_space();
	test_lists();

	printf("checks: %u\n", test_checks);
	if (test_failures != 0U) {
		printf("libuserfs-host-test: FAIL\n");
		return 1;
	}
	printf("libuserfs-host-test: PASS\n");
	return 0;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mount of mount.h.  Two threads take the kernel's requests and never
 * wait: what folder.h knows is answered at once, the rest later from a
 * worker.  The kernel's number 1 is the top of the folders.
 *
 * Closing goes in this order, so that every request is answered before the
 * channel is closed: the receiving threads, the folders' waiting requests, the
 * server, the workers, the folders.
 */

#include "userland/desktop/remotefiles/mount.h"

#include "userland/base/libuserfs/userfs.h"
#include "userland/desktop/remotefiles/folder.h"
#include "userland/desktop/remotefiles/names.h"
#include "userland/desktop/remotefiles/work.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The threads that make the calls into the backend, and those of them kept for names. */
#define MOUNT_WORKERS		8U
#define MOUNT_NAME_WORKERS	2U

/* The threads that take the kernel's requests. */
#define MOUNT_RECEIVERS		2U

/* How long a receiving thread waits after a failure it cannot tell apart. */
#define MOUNT_RETRY_MS		100

/* The most bytes of the source name the mount table shows. */
#define MOUNT_NAME_MOST		31U

/* The longest path of the directories the mount is given. */
#define MOUNT_PATH_BYTES	4096U

/* One mounted server. */
struct rf_mount {
	struct rf_work *work;
	struct rf_folders *folders;
	struct rf_server *server;
	struct userfs_session *session;
	pthread_t receivers[MOUNT_RECEIVERS];
	unsigned receiving;		/* threads started */
	int stop_pipe[2];		/* a byte ends the receiving */
	atomic_int gone_told;
	void (*gone)(void *context);
	void *context;
	char name[MOUNT_NAME_MOST + 1];
	char directory[MOUNT_PATH_BYTES];
	char lists[MOUNT_PATH_BYTES];
};

/* One request of the kernel that is answered later. */
struct mount_request {
	struct rf_mount *mount;
	struct userfs_call *call;
};

static int mount_lookup(void *context, struct userfs_call *call, uint64_t directory, const char *name);
static int mount_getattr(void *context, struct userfs_call *call, uint64_t node);
static int mount_opendir(void *context, struct userfs_call *call, uint64_t node);
static struct mount_request *mount_request(struct rf_mount *mount, struct userfs_call *call);
static void mount_looked(void *context, int error, const struct rf_shown *shown);
static void mount_listed(void *context, int error, const struct rf_shown_name *names, size_t count);
static uint64_t mount_folder_number(const struct rf_mount *mount, uint64_t node);
static uint64_t mount_kernel_number(const struct rf_mount *mount, uint64_t number);
static void mount_attributes(const struct rf_mount *mount, const struct rf_shown *shown, struct userfs_attr *attr);
static void mount_time(const struct timespec *from, int64_t *seconds, uint32_t *nanoseconds);
static void mount_name(char *name, size_t size, const char *scheme, const char *host);
static int mount_start(struct rf_mount *mount, unsigned wait_seconds);
static void mount_stop_receivers(struct rf_mount *mount);
static void *mount_receive(void *argument);
static int mount_place_try(const char *path, const char *above, int kept);
static int mount_directory_empty(const char *path, int *empty);

/* What the mount answers; the rest of the operations answer EOPNOTSUPP. */
static const struct userfs_operations mount_operations = {
	.lookup = mount_lookup,
	.getattr = mount_getattr,
	.opendir = mount_opendir,
};

/*
 * Makes the directory a server is mounted on: <home>/Servers/<name>.
 */
int
rf_mount_place_make(
	const char *home,
	const char *name,
	int kept,
	char *path,
	size_t size)
{
	struct stat status;
	char above[MOUNT_PATH_BYTES];
	int written;
	int result;
	int error;

	/* The name is one name, not a path. */
	error = rf_name_check(name, RF_NAME_MOST);
	if (error != 0)
		return error;

	/* Builds the path of the folder of the servers. */
	written = snprintf(above, sizeof(above), "%s/%s", home, RF_MOUNT_FOLDER);
	if (written < 0 || (size_t)written >= sizeof(above))
		return ENAMETOOLONG;

	/* The folder of the servers is a directory of the user's own, never a link. */
	result = lstat(above, &status);
	if (result != 0) {
		if (errno != ENOENT)
			return errno;

		/* Makes it when it is not there. */
		result = mkdir(above, 0700);
		if (result != 0 && errno != EEXIST)
			return errno;

		/* Reads it again, made by us or by another. */
		result = lstat(above, &status);
		if (result != 0)
			return errno;
	}

	/* Anything but a directory is in the way. */
	if (!S_ISDIR(status.st_mode))
		return EEXIST;

	/* Builds the mount's path. */
	written = snprintf(path, size, "%s/%s", above, name);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* Makes it usable. */
	error = mount_place_try(path, above, kept);
	if (error != 0)
		return error;

	/* Succeeded: an empty directory, or the mount to take over. */
	return 0;
}

/*
 * Removes the directory of a mount that is gone; only an empty one.
 */
int
rf_mount_place_remove(
	const char *path)
{
	int result;

	/* Removes only an empty directory. */
	result = rmdir(path);
	if (result != 0)
		return errno;

	/* Succeeded: the directory is gone. */
	return 0;
}

/*
 * Mounts a server that was connected once and starts answering the kernel.
 */
int
rf_mount_open(
	const struct rf_mount_options *options,
	struct rf_mount **mount)
{
	struct rf_folders_options folders;
	struct rf_abilities abilities;
	struct rf_mount *made;
	int written;
	int result;
	int error;

	/* A server never reached is not mounted. */
	error = rf_server_abilities(options->server, &abilities);
	if (error != 0)
		return error;

	/* Makes the mount. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Keeps what the caller gave. */
	made->server = options->server;
	made->gone = options->gone;
	made->context = options->context;
	mount_name(made->name, sizeof(made->name), options->scheme, options->host);
	written = snprintf(made->directory, sizeof(made->directory), "%s", options->directory);
	if (written < 0 || (size_t)written >= sizeof(made->directory)) {
		free(made);
		return ENAMETOOLONG;
	}

	/* Keeps the directory of the list files. */
	written = snprintf(made->lists, sizeof(made->lists), "%s", options->lists);
	if (written < 0 || (size_t)written >= sizeof(made->lists)) {
		free(made);
		return ENAMETOOLONG;
	}

	/* The pipe that ends the receiving threads. */
	result = pipe(made->stop_pipe);
	if (result != 0) {
		error = errno;
		free(made);
		return error;
	}

	/* Starts the workers. */
	error = rf_work_open(MOUNT_WORKERS, MOUNT_NAME_WORKERS, &made->work);
	if (error != 0) {
		(void)close(made->stop_pipe[0]);
		(void)close(made->stop_pipe[1]);
		free(made);
		return error;
	}

	/* The numbers of this mount begin from the time it was made. */
	rf_folders_defaults(&folders);
	folders.server = options->server;
	folders.work = made->work;
	folders.boot_seconds = (uint64_t)time(NULL);
	error = rf_folders_open(&folders, &made->folders);
	if (error != 0) {
		rf_work_close(made->work);
		(void)close(made->stop_pipe[0]);
		(void)close(made->stop_pipe[1]);
		free(made);
		return error;
	}

	/* Mounts and starts receiving. */
	error = mount_start(made, options->wait_seconds);
	if (error != 0) {
		/* Nothing was asked of the folders, so they close with the server left alone. */
		rf_folders_halt(made->folders);
		rf_work_close(made->work);
		rf_folders_close(made->folders);
		(void)close(made->stop_pipe[0]);
		(void)close(made->stop_pipe[1]);
		free(made);
		return error;
	}

	*mount = made;

	/* Succeeded: the server's files are in the directory. */
	return 0;
}

/*
 * Ends the mount and stops the server.
 */
void
rf_mount_close(
	struct rf_mount *mount)
{
	mount_stop_receivers(mount);

	/* Answers who waits, ends the calls, finishes the jobs that are left. */
	rf_folders_halt(mount->folders);
	rf_server_stop(mount->server);
	rf_work_close(mount->work);
	rf_folders_close(mount->folders);

	userfs_session_close(mount->session);
	(void)close(mount->stop_pipe[0]);
	(void)close(mount->stop_pipe[1]);
	free(mount);
}

/*
 * Counts the files programs have open in the mount.  The mount serves no file
 * contents yet, so none is ever open.
 */
unsigned
rf_mount_busy(
	struct rf_mount *mount)
{
	(void)mount;

	/* Nothing to lose by taking the mount away. */
	return 0U;
}

/* Asks the folders what a name is. */
static int
mount_lookup(
	void *context,
	struct userfs_call *call,
	uint64_t directory,
	const char *name)
{
	struct rf_mount *mount;
	struct mount_request *request;
	uint64_t number;

	/* Keeps the call for the answer. */
	mount = context;
	request = mount_request(mount, call);
	if (request == NULL)
		return EIO;

	number = mount_folder_number(mount, directory);
	rf_folders_look(mount->folders, number, name, mount_looked, request);

	/* Succeeded: the answer comes from the folders. */
	return 0;
}

/* Asks the folders what a node is. */
static int
mount_getattr(
	void *context,
	struct userfs_call *call,
	uint64_t node)
{
	struct rf_mount *mount;
	struct mount_request *request;
	uint64_t number;

	/* Keeps the call for the answer. */
	mount = context;
	request = mount_request(mount, call);
	if (request == NULL)
		return EIO;

	number = mount_folder_number(mount, node);
	rf_folders_attr(mount->folders, number, mount_looked, request);

	/* Succeeded: the answer comes from the folders. */
	return 0;
}

/* Asks the folders for the names of a directory. */
static int
mount_opendir(
	void *context,
	struct userfs_call *call,
	uint64_t node)
{
	struct rf_mount *mount;
	struct mount_request *request;
	uint64_t number;

	/* Keeps the call for the answer. */
	mount = context;
	request = mount_request(mount, call);
	if (request == NULL)
		return EIO;

	number = mount_folder_number(mount, node);
	rf_folders_list(mount->folders, number, mount_listed, request);

	/* Succeeded: the answer comes from the folders. */
	return 0;
}

/* Keeps a call for its answer; NULL on no memory. */
static struct mount_request *
mount_request(
	struct rf_mount *mount,
	struct userfs_call *call)
{
	struct mount_request *request;

	/* Makes the request. */
	request = malloc(sizeof(*request));
	if (request == NULL)
		return NULL;

	request->mount = mount;
	request->call = call;

	/* Succeeded: the answer finds the call here. */
	return request;
}

/* Answers a LOOKUP or a GETATTR. */
static void
mount_looked(
	void *context,
	int error,
	const struct rf_shown *shown)
{
	struct mount_request *request;
	struct userfs_attr attr;

	/* An error is answered at once. */
	request = context;
	if (error != 0) {
		(void)userfs_answer_error(request->call, error);
		free(request);
		return;
	}

	mount_attributes(request->mount, shown, &attr);
	(void)userfs_answer_attr(request->call, &attr);
	free(request);
}

/* Answers an OPENDIR with a file of the names. */
static void
mount_listed(
	void *context,
	int error,
	const struct rf_shown_name *names,
	size_t count)
{
	struct mount_request *request;
	struct userfs_list *list;
	uint64_t number;
	uint32_t type;
	size_t index;

	/* Makes the list file. */
	request = context;
	list = NULL;
	if (error == 0) {
		error = userfs_list_begin(request->mount->lists, &list);
		if (error != 0)
			error = EIO;
	}

	/* Writes every name into it. */
	for (index = 0; error == 0 && index < count; index++) {
		type = S_IFREG;
		if (names[index].kind == RF_KIND_FOLDER)
			type = S_IFDIR;

		/* Adds the name with the kernel's number. */
		number = mount_kernel_number(request->mount, names[index].number);
		error = userfs_list_add(list, number, type, names[index].name);
		if (error != 0)
			error = EIO;
	}

	/* A list that could not be made is answered with why. */
	if (error != 0) {
		if (list != NULL)
			userfs_list_end(list);

		/* Answers why. */
		(void)userfs_answer_error(request->call, error);
		free(request);
		return;
	}

	(void)userfs_answer_list(request->call, list);
	free(request);
}

/* The folders' number of a node the kernel names. */
static uint64_t
mount_folder_number(
	const struct rf_mount *mount,
	uint64_t node)
{
	uint64_t top;

	/* Only the top's number differs. */
	if (node != USERFS_ROOT_NODE)
		return node;

	top = rf_folders_top(mount->folders);

	/* Succeeded: the top. */
	return top;
}

/* The kernel's number of a node of the folders. */
static uint64_t
mount_kernel_number(
	const struct rf_mount *mount,
	uint64_t number)
{
	uint64_t top;

	/* Only the top's number differs. */
	top = rf_folders_top(mount->folders);
	if (number == top)
		return USERFS_ROOT_NODE;

	/* Succeeded: the same number. */
	return number;
}

/* Writes what the server told in the kernel's words. */
static void
mount_attributes(
	const struct rf_mount *mount,
	const struct rf_shown *shown,
	struct userfs_attr *attr)
{
	const struct rf_info *info;
	const struct timespec *modified;
	const struct timespec *changed;
	const struct timespec *accessed;
	static const struct timespec never;
	unsigned mode;
	unsigned owner;
	uint64_t size;

	info = &shown->info;
	memset(attr, 0, sizeof(*attr));
	attr->node = mount_kernel_number(mount, shown->number);

	/* A size past what an offset can hold is shown as the largest. */
	size = info->size;
	if (size > (uint64_t)INT64_MAX)
		size = (uint64_t)INT64_MAX;

	/* Counts the blocks the size takes. */
	attr->size = size;
	attr->blocks = size / 512 + (size % 512 != 0);

	/* The server's permissions for anybody are the user's own; without them the usual ones. */
	if ((info->known & RF_INFO_MODE) != 0) {
		owner = (info->mode | info->mode >> 3 | info->mode >> 6) & 07;
		mode = owner << 6 | (info->mode & 077);
	} else if (info->kind == RF_KIND_FOLDER) {
		mode = 0755;
	} else {
		mode = 0644;
	}

	/* Says what kind it is. */
	attr->nlink = 1;
	attr->mode = S_IFREG | mode;
	if (info->kind == RF_KIND_FOLDER) {
		attr->nlink = 2;
		attr->mode = S_IFDIR | mode;
	}

	/* A time the server did not tell is the time of the last change of the bytes. */
	modified = &never;
	if ((info->known & RF_INFO_MODIFIED) != 0)
		modified = &info->modified;

	/* The change time, else the modification's. */
	changed = modified;
	if ((info->known & RF_INFO_CHANGED) != 0)
		changed = &info->changed;

	/* The access time, else the modification's. */
	accessed = modified;
	if ((info->known & RF_INFO_ACCESSED) != 0)
		accessed = &info->accessed;

	/* Writes the three times. */
	mount_time(modified, &attr->mtime, &attr->mtime_nsec);
	mount_time(changed, &attr->ctime, &attr->ctime_nsec);
	mount_time(accessed, &attr->atime, &attr->atime_nsec);
}

/* Splits a time, keeping the nanoseconds in their range. */
static void
mount_time(
	const struct timespec *from,
	int64_t *seconds,
	uint32_t *nanoseconds)
{
	long nsec;

	/* Keeps the nanoseconds in range. */
	nsec = from->tv_nsec;
	if (nsec < 0)
		nsec = 0;

	/* The kernel refuses a second or more. */
	if (nsec > 999999999L)
		nsec = 999999999L;

	/* Writes them. */
	*seconds = (int64_t)from->tv_sec;
	*nanoseconds = (uint32_t)nsec;
}

/* Makes the source name "<scheme>:<host>" from the bytes the kernel takes. */
static void
mount_name(
	char *name,
	size_t size,
	const char *scheme,
	const char *host)
{
	size_t index;

	/* Makes the name, then replaces the bytes the kernel refuses. */
	(void)snprintf(name, size, "%s:%s", scheme, host);
	for (index = 0; name[index] != '\0'; index++) {
		if (name[index] < 0x21 || name[index] > 0x7e)
			name[index] = '_';
	}

	/* A name may not begin with '/'. */
	if (name[0] == '/')
		name[0] = '_';
}

/* Mounts and starts the receiving threads; 0 or an errno with nothing left mounted. */
static int
mount_start(
	struct rf_mount *mount,
	unsigned wait_seconds)
{
	struct userfs_options options;
	int descriptor;
	int flags;
	unsigned index;
	int error;

	/* Mounts on the directory. */
	memset(&options, 0, sizeof(options));
	options.directory = mount->directory;
	options.name = mount->name;
	options.flags = USERFS_MOUNT_READONLY;
	options.wait_seconds = wait_seconds;
	error = userfs_session_open(&options, &mount_operations, mount, &mount->session);
	if (error != 0)
		return error;

	/* Two threads wait in poll, so the one that loses a request must not block in it. */
	descriptor = userfs_session_descriptor(mount->session);
	flags = fcntl(descriptor, F_GETFL);
	if (flags >= 0)
		flags = fcntl(descriptor, F_SETFL, flags | O_NONBLOCK);

	/* Without that flag a thread could block for ever. */
	if (flags < 0) {
		error = errno;
		userfs_session_close(mount->session);
		return error;
	}

	/* Starts the threads. */
	for (index = 0; index < MOUNT_RECEIVERS; index++) {
		error = pthread_create(&mount->receivers[index], NULL, mount_receive, mount);
		if (error != 0) {
			mount_stop_receivers(mount);
			userfs_session_close(mount->session);
			return error;
		}

		mount->receiving++;
	}

	/* Succeeded: the kernel's requests are taken. */
	return 0;
}

/* Ends the receiving threads and waits for them. */
static void
mount_stop_receivers(
	struct rf_mount *mount)
{
	ssize_t written;
	unsigned index;
	char byte;

	/* The byte is never read, so that it ends every thread. */
	byte = 'q';
	do {
		written = write(mount->stop_pipe[1], &byte, 1);
	} while (written < 0 && errno == EINTR);

	/* Waits for them. */
	for (index = 0; index < mount->receiving; index++)
		(void)pthread_join(mount->receivers[index], NULL);

	/* No thread receives now. */
	mount->receiving = 0;
}

/* Takes the kernel's requests until the mount closes or is unmounted. */
static void *
mount_receive(
	void *argument)
{
	struct rf_mount *mount;
	struct pollfd polled[2];
	int ready;
	int told;
	int error;

	mount = argument;
	polled[0].fd = userfs_session_descriptor(mount->session);
	polled[0].events = POLLIN;
	polled[1].fd = mount->stop_pipe[0];
	polled[1].events = POLLIN;

	/* Takes requests until told to end. */
	for (;;) {
		polled[0].revents = 0;
		polled[1].revents = 0;
		ready = poll(polled, 2U, -1);
		if (ready < 0 && errno == EINTR)
			continue;

		/* Told to end, or the poll failed. */
		if (ready < 0 || polled[1].revents != 0)
			break;

		/* Nothing from the kernel. */
		if (polled[0].revents == 0)
			continue;

		/* One request; the other thread may have taken it. */
		error = userfs_session_serve(mount->session);
		if (error == 0 || error == EAGAIN || error == EINTR)
			continue;

		/* The mount was taken away: told once. */
		if (error == ENODEV) {
			told = atomic_exchange(&mount->gone_told, 1);
			if (told == 0 && mount->gone != NULL)
				mount->gone(mount->context);

			/* Nothing more will come. */
			break;
		}

		/* Anything else passes; wait a while, or until told to end. */
		(void)poll(&polled[1], 1U, MOUNT_RETRY_MS);
	}

	/* Succeeded: the thread ends. */
	return NULL;
}

/* Makes path usable as a mount's directory: 0, EEXIST when it is taken, or an errno. */
static int
mount_place_try(
	const char *path,
	const char *above,
	int kept)
{
	struct stat status;
	struct stat parent;
	int result;
	int empty;
	int error;

	/* Nothing there: made. */
	result = lstat(path, &status);
	if (result != 0 && errno == ENOENT) {
		result = mkdir(path, 0500);
		if (result != 0)
			return errno;

		/* Succeeded: made. */
		return 0;
	}

	/* A mount whose daemon is gone may refuse stat; the mount takes it over. */
	if (result != 0) {
		if (kept != 0)
			return 0;

		/* Not the daemon's to take over. */
		return EEXIST;
	}

	/* Anything but a directory is in the way. */
	if (!S_ISDIR(status.st_mode))
		return EEXIST;

	/* Another file system than the parent's is a mount. */
	result = stat(above, &parent);
	if (result != 0)
		return errno;

	/* A mount is on it: the daemon's own is taken over. */
	if (status.st_dev != parent.st_dev) {
		if (kept != 0)
			return 0;

		/* Somebody else's mount. */
		return EEXIST;
	}

	/* A plain directory is used only when nothing is in it. */
	error = mount_directory_empty(path, &empty);
	if (error != 0)
		return error;

	/* A directory with anything in it is left alone. */
	if (empty == 0)
		return EEXIST;

	/* Succeeded: an empty directory. */
	return 0;
}

/* Says whether a directory has no entry. */
static int
mount_directory_empty(
	const char *path,
	int *empty)
{
	DIR *directory;
	struct dirent *entry;
	int dot;
	int dot_dot;
	int error;

	/* Reads the directory's entries. */
	*empty = 0;
	directory = opendir(path);
	if (directory == NULL)
		return errno;

	/* Stops at the first entry other than the two every directory has. */
	for (;;) {
		errno = 0;
		entry = readdir(directory);
		if (entry == NULL)
			break;

		/* Passes over the directory itself and its parent. */
		dot = strcmp(entry->d_name, ".");
		dot_dot = strcmp(entry->d_name, "..");
		if (dot != 0 && dot_dot != 0)
			break;
	}

	/* Tells an end from a failure. */
	error = errno;
	(void)closedir(directory);
	if (entry != NULL)
		return 0;

	/* A failure to read is not emptiness. */
	if (error != 0)
		return error;

	/* Says so. */
	*empty = 1;

	/* Succeeded: nothing is in it. */
	return 0;
}

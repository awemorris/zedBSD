/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mount of mount.h.  Two threads take the kernel's requests and never
 * wait for the server: what folder.h knows is answered at once, the rest later
 * from a worker.  Files are read through the copies of content.h; with a
 * directory for what is not sent they are also written, through the changes of
 * change.h.  The kernel's number 1 is the top of the folders.
 *
 * Closing goes in this order, so that every request is answered before the
 * channel is closed: the receiving threads, the waiting requests of the
 * folders, the contents and the changes, the server, the workers, the
 * contents, the changes, the edits, the folders, the copies.
 */

#include "userland/desktop/remotefiles/mount.h"

#include "userland/base/libuserfs/userfs.h"
#include "userland/desktop/remotefiles/cache.h"
#include "userland/desktop/remotefiles/change.h"
#include "userland/desktop/remotefiles/content.h"
#include "userland/desktop/remotefiles/edit.h"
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

/* The least time between two askings of the server's free space, and the longest one may take. */
#define MOUNT_SPACE_EVERY_MS	60000
#define MOUNT_SPACE_WAIT_MS	20000

/* The block the free space is told in. */
#define MOUNT_SPACE_BLOCK	4096U

/* The most bytes of the source name the mount table shows. */
#define MOUNT_NAME_MOST		31U

/* The longest path of the directories the mount is given. */
#define MOUNT_PATH_BYTES	4096U

/* A test build divides the times of the sending by this. */
#ifndef RF_TIME_DIV
#define RF_TIME_DIV		1LL
#endif

/*
 * The job that asks the server's free space.  busy is 1 while it is queued or
 * running; next_ms is when it may be asked again.
 */
struct mount_space {
	struct rf_job job;		/* first */
	struct rf_mount *mount;
	atomic_int busy;
	atomic_llong next_ms;
};

/* One mounted server. */
struct rf_mount {
	struct rf_work *work;
	struct rf_folders *folders;
	struct rf_server *server;
	struct rf_cache *cache;
	struct rf_edits *edits;		/* NULL: nothing is written */
	struct rf_changes *changes;	/* NULL: nothing is written */
	struct rf_contents *contents;
	struct userfs_session *session;
	struct mount_space space;
	int can_space;			/* the server tells its free space */
	pthread_t receivers[MOUNT_RECEIVERS];
	unsigned receiving;		/* threads started */
	int stop_pipe[2];		/* a byte ends the receiving */
	atomic_int gone_told;
	void (*gone)(void *context);
	void (*troubled)(void *context, const struct rf_change_state *state);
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
static int mount_open(void *context, struct userfs_call *call, uint64_t node, uint64_t content, uint32_t flags);
static int mount_fetch(void *context, struct userfs_call *call, uint64_t node, uint64_t content, uint64_t offset, uint64_t length);
static void mount_release(void *context, uint64_t node, uint64_t content, uint32_t flags, const struct userfs_attr *attr);
static int mount_modify(void *context, struct userfs_call *call, uint64_t node, uint64_t content);
static int mount_sync(void *context, struct userfs_call *call, uint64_t node, uint64_t content);
static void mount_stored(void *context, uint64_t node, const struct rf_info *info, const struct timespec *modified, const struct timespec *changed);
static void mount_ended(void *context, uint64_t node);
static void mount_troubled(void *context, const struct rf_change_state *state);
static void mount_ask_space(struct rf_mount *mount);
static void mount_space_run(struct rf_job *job);
static int64_t mount_now_ms(void);
static struct mount_request *mount_request(struct rf_mount *mount, struct userfs_call *call);
static void mount_looked(void *context, int error, const struct rf_shown *shown);
static void mount_listed(void *context, int error, const struct rf_shown_name *names, size_t count);
static uint64_t mount_folder_number(const struct rf_mount *mount, uint64_t node);
static uint64_t mount_kernel_number(const struct rf_mount *mount, uint64_t number);
static void mount_name(char *name, size_t size, const char *scheme, const char *host);
static int mount_start(struct rf_mount *mount, const struct rf_mount_options *options);
static int mount_contents(struct rf_mount *mount, const struct rf_mount_options *options);
static int mount_writing(struct rf_mount *mount, const struct rf_mount_options *options);
static void mount_stop_receivers(struct rf_mount *mount);
static void *mount_receive(void *argument);
static int mount_place_try(const char *path, const char *above, int kept);
static int mount_directory_empty(const char *path, int *empty);

/* What a mount that writes answers; the rest of the operations answer EOPNOTSUPP. */
static const struct userfs_operations mount_write_operations = {
	.lookup = mount_lookup,
	.getattr = mount_getattr,
	.opendir = mount_opendir,
	.open = mount_open,
	.fetch = mount_fetch,
	.modify = mount_modify,
	.sync = mount_sync,
	.release = mount_release,
};

/* What a read-only mount answers; the rest of the operations answer EOPNOTSUPP. */
static const struct userfs_operations mount_operations = {
	.lookup = mount_lookup,
	.getattr = mount_getattr,
	.opendir = mount_opendir,
	.open = mount_open,
	.fetch = mount_fetch,
	.release = mount_release,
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

	/* The copies need a directory and the mark of this start of the machine. */
	if (options->cache == NULL || options->boot == NULL)
		return EINVAL;

	/* Makes the mount. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Keeps what the caller gave and what the server can do. */
	made->server = options->server;
	made->can_space = (abilities.can & RF_CAN_SPACE) != 0U;
	made->space.job.run = mount_space_run;
	made->space.job.lane = RF_LANE_NAME;
	made->space.mount = made;
	atomic_init(&made->space.busy, 0);
	atomic_init(&made->space.next_ms, 0);
	made->gone = options->gone;
	made->troubled = options->troubled;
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
	error = mount_start(made, options);
	if (error != 0) {
		/* The server is left to the caller; what the start made is undone in the order of a close. */
		rf_folders_halt(made->folders);
		if (made->contents != NULL)
			rf_contents_halt(made->contents);
		if (made->changes != NULL)
			rf_changes_halt(made->changes);

		/* The jobs end before what they use goes. */
		rf_work_close(made->work);
		if (made->contents != NULL)
			rf_contents_close(made->contents);
		if (made->changes != NULL)
			rf_changes_close(made->changes);
		if (made->edits != NULL)
			rf_edits_close(made->edits);
		rf_folders_close(made->folders);
		if (made->cache != NULL)
			rf_cache_close(made->cache);
		if (made->session != NULL)
			userfs_session_close(made->session);
		(void)close(made->stop_pipe[0]);
		(void)close(made->stop_pipe[1]);
		free(made);
		return error;
	}

	*mount = made;

	/* The free space is shown as soon as the server tells it. */
	mount_ask_space(made);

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
	rf_contents_halt(mount->contents);
	if (mount->changes != NULL)
		rf_changes_halt(mount->changes);
	rf_server_stop(mount->server);
	rf_work_close(mount->work);

	/* Nothing uses the folders or the copies now. */
	rf_contents_close(mount->contents);
	if (mount->changes != NULL)
		rf_changes_close(mount->changes);
	if (mount->edits != NULL)
		rf_edits_close(mount->edits);
	rf_folders_close(mount->folders);
	rf_cache_close(mount->cache);

	userfs_session_close(mount->session);
	(void)close(mount->stop_pipe[0]);
	(void)close(mount->stop_pipe[1]);
	free(mount);
}

/*
 * Counts the files programs have open in the mount.
 */
unsigned
rf_mount_busy(
	struct rf_mount *mount)
{
	unsigned open;

	open = rf_contents_busy(mount->contents);

	/* Succeeded: taking the mount away would lose this many. */
	return open;
}

/*
 * Counts the changes that are not on the server: those on their way or left by
 * an earlier run, and those that are blocked.
 */
void
rf_mount_unsent(
	struct rf_mount *mount,
	unsigned *waiting,
	unsigned *blocked)
{
	*waiting = 0U;
	*blocked = 0U;
	if (mount->changes != NULL)
		rf_changes_count(mount->changes, waiting, blocked);
}

/*
 * Lists the changes of this run that are not on the server.
 */
int
rf_mount_unsent_list(
	struct rf_mount *mount,
	int (*each)(void *context, const struct rf_change_state *state),
	void *context)
{
	int result;

	/* A mount that only reads has none. */
	if (mount->changes == NULL)
		return 0;
	result = rf_changes_list(mount->changes, each, context);

	/* Succeeded: what the list said. */
	return result;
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
	mount_ask_space(mount);

	/* Succeeded: the answer comes from the folders. */
	return 0;
}

/* Tells what a node is: an open one as its programs read it, else what the folders know. */
static int
mount_getattr(
	void *context,
	struct userfs_call *call,
	uint64_t node)
{
	struct rf_mount *mount;
	struct mount_request *request;
	struct rf_shown shown;
	struct userfs_attr attr;
	uint64_t number;
	int open;

	/* An open file does not change under its programs. */
	mount = context;
	number = mount_folder_number(mount, node);
	mount_ask_space(mount);
	open = rf_contents_shown(mount->contents, number, &shown);
	if (open != 0) {
		rf_contents_attributes(&shown, node, &attr);
		(void)userfs_answer_attr(call, &attr);
		return 0;
	}

	/* Keeps the call for the answer. */
	request = mount_request(mount, call);
	if (request == NULL)
		return EIO;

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
	mount_ask_space(mount);

	/* Succeeded: the answer comes from the folders. */
	return 0;
}

/* Opens a file: the contents answer when the server said what it is. */
static int
mount_open(
	void *context,
	struct userfs_call *call,
	uint64_t node,
	uint64_t content,
	uint32_t flags)
{
	struct rf_mount *mount;
	uint64_t number;
	int error;

	mount = context;
	mount_ask_space(mount);
	number = mount_folder_number(mount, node);
	error = rf_contents_start(mount->contents, call, number, content, flags);
	if (error != 0)
		return error;

	/* Succeeded: the contents answer the call. */
	return 0;
}

/* Brings bytes of an open file. */
static int
mount_fetch(
	void *context,
	struct userfs_call *call,
	uint64_t node,
	uint64_t content,
	uint64_t offset,
	uint64_t length)
{
	struct rf_mount *mount;
	int error;

	(void)node;

	mount = context;
	mount_ask_space(mount);
	error = rf_contents_fetch(mount->contents, call, content, offset, length);
	if (error != 0)
		return error;

	/* Succeeded: the contents answer the call. */
	return 0;
}

/* Lets go of an open file. */
static void
mount_release(
	void *context,
	uint64_t node,
	uint64_t content,
	uint32_t flags,
	const struct userfs_attr *attr)
{
	struct rf_mount *mount;

	(void)node;

	mount = context;
	rf_contents_release(mount->contents, content, flags, attr);
}

/* A program is about to write an open file. */
static int
mount_modify(
	void *context,
	struct userfs_call *call,
	uint64_t node,
	uint64_t content)
{
	struct rf_mount *mount;
	int error;

	(void)node;

	mount = context;
	mount_ask_space(mount);
	error = rf_contents_modify(mount->contents, call, content);
	if (error != 0)
		return error;

	/* Succeeded: the contents answer the call. */
	return 0;
}

/* A program's fsync. */
static int
mount_sync(
	void *context,
	struct userfs_call *call,
	uint64_t node,
	uint64_t content)
{
	struct rf_mount *mount;
	int error;

	(void)node;

	mount = context;
	error = rf_contents_sync(mount->contents, call, content);
	if (error != 0)
		return error;

	/* Succeeded: the contents answer the call. */
	return 0;
}

/* The server has a change now, as info says. */
static void
mount_stored(
	void *context,
	uint64_t node,
	const struct rf_info *info,
	const struct timespec *modified,
	const struct timespec *changed)
{
	struct rf_mount *mount;

	mount = context;
	rf_folders_wrote(mount->folders, node, info, modified, changed);
}

/* A change is gone. */
static void
mount_ended(
	void *context,
	uint64_t node)
{
	struct rf_mount *mount;

	mount = context;
	rf_contents_let(mount->contents, node);
}

/* Tells the owner of the mount of a change that is not on the server. */
static void
mount_troubled(
	void *context,
	const struct rf_change_state *state)
{
	struct rf_mount *mount;

	mount = context;
	if (mount->troubled != NULL)
		mount->troubled(mount->context, state);
}

/* Has a worker ask the server's free space when it has not for a minute. */
static void
mount_ask_space(
	struct rf_mount *mount)
{
	int64_t now_ms;
	long long next_ms;
	int busy;
	int added;

	/* A server that does not tell it is not asked. */
	if (mount->can_space == 0)
		return;

	/* Not more often than once a minute. */
	now_ms = mount_now_ms();
	next_ms = atomic_load(&mount->space.next_ms);
	if (now_ms < (int64_t)next_ms)
		return;

	/* One asking at a time. */
	busy = atomic_exchange(&mount->space.busy, 1);
	if (busy != 0)
		return;

	/* The next one is a minute from now. */
	atomic_store(&mount->space.next_ms, (long long)(now_ms + MOUNT_SPACE_EVERY_MS));
	added = rf_work_add(mount->work, &mount->space.job);
	if (added != 0)
		atomic_store(&mount->space.busy, 0);
}

/* Asks the server's free space and tells the kernel; on a worker. */
static void
mount_space_run(
	struct rf_job *job)
{
	struct mount_space *asking;
	struct rf_mount *mount;
	const struct rf_backend *backend;
	struct userfs_space space;
	struct rf_turn turn;
	uint64_t total;
	uint64_t left;
	int error;

	asking = (struct mount_space *)job;
	mount = asking->mount;
	backend = rf_server_backend(mount->server);

	/* An unreachable server is asked again later. */
	total = 0;
	left = 0;
	error = rf_server_enter(mount->server, &turn, MOUNT_SPACE_WAIT_MS, MOUNT_SPACE_WAIT_MS, 0);
	if (error == 0) {
		error = backend->space(turn.object, &turn.call, &total, &left);
		rf_server_leave(mount->server, &turn, error);
	}

	/* The counts stay within what the kernel takes. */
	if (error == 0) {
		if (total > (uint64_t)INT64_MAX)
			total = (uint64_t)INT64_MAX;

		/* Not more left than there is. */
		if (left > total)
			left = total;

		memset(&space, 0, sizeof(space));
		space.block_size = MOUNT_SPACE_BLOCK;
		space.blocks = total / MOUNT_SPACE_BLOCK;
		space.blocks_free = left / MOUNT_SPACE_BLOCK;
		(void)userfs_space(mount->session, &space);
	}

	atomic_store(&asking->busy, 0);
}

/* Reads the monotonic clock in milliseconds. */
static int64_t
mount_now_ms(
	void)
{
	struct timespec now;
	int read_clock;
	int64_t now_ms;

	/* Reads the clock that never goes back. */
	read_clock = clock_gettime(CLOCK_MONOTONIC, &now);
	if (read_clock != 0)
		return 0;

	/* Counts in 64 bits, so that a narrow time_t cannot overflow. */
	now_ms = (int64_t)now.tv_sec * 1000;
	now_ms += (int64_t)(now.tv_nsec / 1000000);

	/* Succeeded: the time in milliseconds. */
	return now_ms;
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
	struct rf_mount *mount;
	struct rf_shown told;
	struct userfs_attr attr;
	int open;

	/* An error is answered at once. */
	request = context;
	if (error != 0) {
		(void)userfs_answer_error(request->call, error);
		free(request);
		return;
	}

	/* A writing mount shows an open or changed file as its programs have it, and a written one with their times. */
	mount = request->mount;
	told = *shown;
	open = 0;
	if (mount->changes != NULL)
		open = rf_contents_shown(mount->contents, shown->number, &told);
	if (open == 0 && mount->changes != NULL)
		rf_folders_show_times(mount->folders, told.number, &told.info);

	rf_contents_attributes(&told, mount_kernel_number(mount, told.number), &attr);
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

/* Mounts, makes the contents and starts the receiving threads; on an errno the caller undoes what was made. */
static int
mount_start(
	struct rf_mount *mount,
	const struct rf_mount_options *given)
{
	struct userfs_options options;
	const struct userfs_operations *operations;
	int descriptor;
	int flags;
	unsigned index;
	int error;

	/* Mounts on the directory; only one with a place for what is not sent writes. */
	memset(&options, 0, sizeof(options));
	options.directory = mount->directory;
	options.name = mount->name;
	options.wait_seconds = given->wait_seconds;
	operations = &mount_write_operations;
	if (given->edits == NULL) {
		options.flags = USERFS_MOUNT_READONLY;
		operations = &mount_operations;
	}
	error = userfs_session_open(&options, operations, mount, &mount->session);
	if (error != 0) {
		mount->session = NULL;
		return error;
	}

	/* What an earlier run left in the copies may be read only once the mount stands. */
	error = mount_contents(mount, given);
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
		return error;
	}

	/* Starts the threads. */
	for (index = 0; index < MOUNT_RECEIVERS; index++) {
		error = pthread_create(&mount->receivers[index], NULL, mount_receive, mount);
		if (error != 0) {
			mount_stop_receivers(mount);
			return error;
		}

		mount->receiving++;
	}

	/* Succeeded: the kernel's requests are taken. */
	return 0;
}

/* Opens the copies and the contents; 0 or an errno. */
static int
mount_contents(
	struct rf_mount *mount,
	const struct rf_mount_options *options)
{
	struct rf_cache_options copies;
	struct rf_contents_options contents;
	int error;

	/* The usual limits of the copies. */
	memset(&copies, 0, sizeof(copies));
	copies.directory = options->cache;
	copies.boot = options->boot;
	copies.floor = UINT64_MAX;
	error = rf_cache_open(&copies, &mount->cache);
	if (error != 0) {
		mount->cache = NULL;
		return error;
	}

	/* What is written is kept and sent. */
	if (options->edits != NULL) {
		error = mount_writing(mount, options);
		if (error != 0)
			return error;
	}

	/* The files read through them. */
	rf_contents_defaults(&contents);
	contents.server = mount->server;
	contents.work = mount->work;
	contents.folders = mount->folders;
	contents.cache = mount->cache;
	contents.session = mount->session;
	contents.top = rf_folders_top(mount->folders);
	contents.changes = mount->changes;
	error = rf_contents_open(&contents, &mount->contents);
	if (error != 0) {
		mount->contents = NULL;
		return error;
	}

	/* Succeeded: files may be opened. */
	return 0;
}

/* Opens what is kept of the changes and the threads that send them; 0 or an errno. */
static int
mount_writing(
	struct rf_mount *mount,
	const struct rf_mount_options *options)
{
	struct rf_edits_options kept;
	struct rf_changes_options changes;
	int error;

	memset(&kept, 0, sizeof(kept));
	kept.directory = options->edits;
	kept.boot = options->boot;
	kept.cache = mount->cache;
	error = rf_edits_open(&kept, &mount->edits);
	if (error != 0) {
		mount->edits = NULL;
		return error;
	}

	rf_changes_defaults(&changes);
	changes.server = mount->server;
	changes.edits = mount->edits;
	changes.stored = mount_stored;
	changes.ended = mount_ended;
	changes.troubled = mount_troubled;
	changes.context = mount;
	changes.hash_ms /= RF_TIME_DIV;
	changes.sync_ms /= RF_TIME_DIV;
	changes.still_ms /= RF_TIME_DIV;
	changes.retry_ms /= RF_TIME_DIV;
	changes.grow_ms /= RF_TIME_DIV;
	error = rf_changes_open(&changes, &mount->changes);
	if (error != 0) {
		mount->changes = NULL;
		return error;
	}

	/* Succeeded: writes may be taken. */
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

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * userfs-sample: a read-only file system made with libuserfs, which treats
 * the tree under a source directory as if it were far away.  Attributes and
 * lists are answered from the source, and the bytes of a file are copied into
 * its local file only when they are read.
 *
 * The source is only walked with openat() and O_NOFOLLOW, one component at a
 * time, so that nothing outside it is shown.  Node numbers are given to paths
 * once and never used again.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../libuserfs/userfs.h"

/* The threads that serve unless -t says otherwise, and the most it may say. */
#define SAMPLE_THREADS			4U
#define SAMPLE_THREADS_MAX		64U

/* How long a mount left busy by an earlier daemon is waited for. */
#define SAMPLE_WAIT_SECONDS		10U

/* The name the local files have before they are unlinked. */
#define SAMPLE_CACHE_TEMPLATE		"/userfs-sample.XXXXXX"

/* A path of the source, which owns the node number that is its index plus one. */
struct sample_node {
	char *path;				/* relative to the source; "" is its top */
	uint32_t type;				/* S_IFREG or S_IFDIR */
};

/* A content the kernel uses: the source file its bytes are read from. */
struct sample_content {
	struct sample_content *next;
	uint64_t content;
	int source;
	unsigned references;			/* the list, and each fetch */
};

/* The daemon. */
struct sample {
	int source;				/* the source directory */
	const char *cache;			/* where the local files are made */
	unsigned long delay_usec;		/* per unit fetched */
	unsigned failures;			/* of 100 units */
	struct userfs_session *session;
	int wake[2];				/* a byte here ends the serving threads */

	pthread_mutex_t lock;			/* of what follows */
	struct sample_node *nodes;
	size_t node_count;
	size_t node_room;
	struct sample_content *contents;
	unsigned long units;			/* the units fetched so far */
};

static int sample_lookup(void *context, struct userfs_call *call, uint64_t directory, const char *name);
static int sample_getattr(void *context, struct userfs_call *call, uint64_t node);
static int sample_opendir(void *context, struct userfs_call *call, uint64_t node);
static int sample_open(void *context, struct userfs_call *call, uint64_t node, uint64_t content, uint32_t flags);
static int sample_fetch(void *context, struct userfs_call *call, uint64_t node, uint64_t content, uint64_t offset,
    uint64_t length);
static void sample_release(void *context, uint64_t node, uint64_t content, uint32_t flags, const struct userfs_attr *attr);
static uint64_t sample_number(struct sample *sample, const char *path, uint32_t type);
static int sample_path(struct sample *sample, uint64_t node, const char **path, uint32_t *type);
static char *sample_child(const char *parent, const char *name);
static int sample_open_parent(const struct sample *sample, const char *path, int *directory, const char **leaf);
static int sample_open_path(const struct sample *sample, const char *path, int flags, int *descriptor);
static int sample_stat(const struct sample *sample, const char *path, struct stat *status);
static void sample_attributes(const struct stat *status, uint64_t node, struct userfs_attr *attr);
static int sample_list(struct sample *sample, const char *path, DIR *stream, struct userfs_list *list);
static int sample_temporary(const struct sample *sample, off_t size, int *descriptor);
static void sample_content_put(struct sample *sample, struct sample_content *content);
static int sample_fetch_units(struct sample *sample, const struct sample_content *content, uint64_t offset, uint64_t length);
static int sample_mount_point(const char *directory);
static void *sample_serve(void *argument);
static int sample_number_option(const char *text, unsigned long maximum, unsigned long *result);
static void sample_usage(void);

static const struct userfs_operations sample_operations = {
	.lookup = sample_lookup,
	.getattr = sample_getattr,
	.opendir = sample_opendir,
	.open = sample_open,
	.fetch = sample_fetch,
	.release = sample_release
};

/* Shows the source on the mount point until SIGINT or SIGTERM. */
int
main(
	int argc,
	char **argv)
{
	static struct sample sample;
	struct userfs_options options;
	pthread_t threads[SAMPLE_THREADS_MAX];
	unsigned long number;
	unsigned long threads_wanted;
	unsigned started;
	unsigned i;
	const char *mount_point;
	const char *cache;
	sigset_t signals;
	int flags;
	int option;
	int received;
	int error;

	threads_wanted = SAMPLE_THREADS;
	while ((option = getopt(argc, argv, "rd:f:t:")) != -1) {
		switch (option) {
		case 'r':
			/* The mount is read-only either way. */
			break;
		case 'd':
			if (sample_number_option(optarg, 1000000000UL, &sample.delay_usec) != 0) {
				sample_usage();
				return 2;
			}
			break;
		case 'f':
			if (sample_number_option(optarg, 100UL, &number) != 0) {
				sample_usage();
				return 2;
			}
			sample.failures = (unsigned)number;
			break;
		case 't':
			if (sample_number_option(optarg, SAMPLE_THREADS_MAX, &threads_wanted) != 0 || threads_wanted == 0UL) {
				sample_usage();
				return 2;
			}
			break;
		default:
			sample_usage();
			return 2;
		}
	}
	if (argc - optind != 2) {
		sample_usage();
		return 2;
	}
	mount_point = argv[optind + 1];

	cache = getenv("TMPDIR");
	if (cache == NULL || cache[0] == '\0')
		cache = "/tmp";
	sample.cache = cache;

	error = pthread_mutex_init(&sample.lock, NULL);
	if (error != 0) {
		fprintf(stderr, "userfs-sample: %s\n", strerror(error));
		return 1;
	}

	sample.source = open(argv[optind], O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (sample.source < 0) {
		fprintf(stderr, "userfs-sample: %s: %s\n", argv[optind], strerror(errno));
		return 1;
	}

	/* The top of the source is the root node, the first number. */
	if (sample_number(&sample, "", S_IFDIR) != USERFS_ROOT_NODE) {
		fprintf(stderr, "userfs-sample: %s\n", strerror(ENOMEM));
		return 1;
	}

	error = sample_mount_point(mount_point);
	if (error != 0) {
		fprintf(stderr, "userfs-sample: %s: %s\n", mount_point, strerror(error));
		return 1;
	}

	/* The signals end the daemon through sigwait(), so every thread blocks them. */
	sigemptyset(&signals);
	sigaddset(&signals, SIGINT);
	sigaddset(&signals, SIGTERM);
	error = pthread_sigmask(SIG_BLOCK, &signals, NULL);
	if (error != 0) {
		fprintf(stderr, "userfs-sample: %s\n", strerror(error));
		return 1;
	}

	memset(&options, 0, sizeof(options));
	options.directory = mount_point;
	options.name = "userfs-sample";
	options.flags = USERFS_MOUNT_READONLY;
	options.wait_seconds = SAMPLE_WAIT_SECONDS;
	error = userfs_session_open(&options, &sample_operations, &sample, &sample.session);
	if (error != 0) {
		fprintf(stderr, "userfs-sample: cannot mount on %s: %s\n", mount_point, strerror(error));
		return 1;
	}

	/* Threads wait in poll(), so that they can be told to end. */
	flags = fcntl(userfs_session_descriptor(sample.session), F_GETFL);
	if (flags < 0 || fcntl(userfs_session_descriptor(sample.session), F_SETFL, flags | O_NONBLOCK) != 0 ||
	    pipe(sample.wake) != 0) {
		fprintf(stderr, "userfs-sample: %s\n", strerror(errno));
		userfs_session_close(sample.session);
		return 1;
	}

	error = 0;
	for (started = 0U; started < (unsigned)threads_wanted; started++) {
		error = pthread_create(&threads[started], NULL, sample_serve, &sample);
		if (error != 0)
			break;
	}
	if (started == 0U) {
		fprintf(stderr, "userfs-sample: %s\n", strerror(error));
		userfs_session_close(sample.session);
		return 1;
	}

	fprintf(stderr, "userfs-sample: %s is shown on %s\n", argv[optind], mount_point);

	do {
		error = sigwait(&signals, &received);
	} while (error == EINTR);

	/* The byte stays in the pipe, so every thread sees it. */
	while (write(sample.wake[1], "", 1U) < 0 && errno == EINTR)
		;
	for (i = 0U; i < started; i++)
		(void)pthread_join(threads[i], NULL);

	userfs_session_close(sample.session);

	/* Succeeded: the mount is given up. */
	return 0;
}

/* Answers the node of a name in a directory. */
static int
sample_lookup(
	void *context,
	struct userfs_call *call,
	uint64_t directory,
	const char *name)
{
	struct sample *sample;
	struct userfs_attr attr;
	struct stat status;
	const char *parent;
	uint32_t type;
	uint64_t node;
	char *path;
	int error;

	sample = context;
	error = sample_path(sample, directory, &parent, &type);
	if (error != 0)
		return error;

	path = sample_child(parent, name);
	if (path == NULL)
		return EIO;

	error = sample_stat(sample, path, &status);
	node = 0U;
	if (error == 0) {
		node = sample_number(sample, path, (uint32_t)(status.st_mode & S_IFMT));
		if (node == 0U)
			error = EIO;
	}
	free(path);
	if (error != 0)
		return error;

	sample_attributes(&status, node, &attr);
	(void)userfs_answer_attr(call, &attr);

	/* Succeeded: the call is answered. */
	return 0;
}

/* Answers the attributes of a node. */
static int
sample_getattr(
	void *context,
	struct userfs_call *call,
	uint64_t node)
{
	struct sample *sample;
	struct userfs_attr attr;
	struct stat status;
	const char *path;
	uint32_t type;
	int error;

	sample = context;
	error = sample_path(sample, node, &path, &type);
	if (error != 0)
		return error;

	/* A path that is gone, or is now another kind of file, is a node that is gone. */
	error = sample_stat(sample, path, &status);
	if (error == ENOENT || (error == 0 && (uint32_t)(status.st_mode & S_IFMT) != type))
		return ESTALE;
	if (error != 0)
		return error;

	sample_attributes(&status, node, &attr);
	(void)userfs_answer_attr(call, &attr);

	/* Succeeded: the call is answered. */
	return 0;
}

/* Answers the list of a directory, made anew each time. */
static int
sample_opendir(
	void *context,
	struct userfs_call *call,
	uint64_t node)
{
	struct sample *sample;
	struct userfs_list *list;
	const char *path;
	uint32_t type;
	DIR *stream;
	int descriptor;
	int error;

	sample = context;
	error = sample_path(sample, node, &path, &type);
	if (error != 0)
		return error;

	error = sample_open_path(sample, path, O_RDONLY | O_DIRECTORY, &descriptor);
	if (error != 0)
		return error;
	stream = fdopendir(descriptor);
	if (stream == NULL) {
		error = errno;
		(void)close(descriptor);
		return error;
	}

	error = userfs_list_begin(sample->cache, &list);
	if (error != 0) {
		(void)closedir(stream);
		return error;
	}

	error = sample_list(sample, path, stream, list);
	(void)closedir(stream);
	if (error != 0) {
		userfs_list_end(list);
		return error;
	}

	(void)userfs_answer_list(call, list);

	/* Succeeded: the call is answered. */
	return 0;
}

/* Makes a local file of a file's size for a new content. */
static int
sample_open(
	void *context,
	struct userfs_call *call,
	uint64_t node,
	uint64_t content,
	uint32_t flags)
{
	struct sample *sample;
	struct sample_content *held;
	struct userfs_attr attr;
	struct stat status;
	const char *path;
	uint32_t type;
	int source;
	int local;
	int error;

	(void)flags;

	sample = context;
	error = sample_path(sample, node, &path, &type);
	if (error != 0)
		return error;

	/* The source file stays open, so a content reads one file even if it is replaced. */
	error = sample_open_path(sample, path, O_RDONLY, &source);
	if (error != 0)
		return error;
	if (fstat(source, &status) != 0) {
		error = errno;
		(void)close(source);
		return error;
	}
	if (!S_ISREG(status.st_mode)) {
		(void)close(source);
		return ESTALE;
	}

	error = sample_temporary(sample, status.st_size, &local);
	if (error != 0) {
		(void)close(source);
		return error;
	}

	held = calloc(1U, sizeof(*held));
	if (held == NULL) {
		(void)close(local);
		(void)close(source);
		return EIO;
	}
	held->content = content;
	held->source = source;
	held->references = 1U;

	/* The content is known before the answer, after which its requests come. */
	(void)pthread_mutex_lock(&sample->lock);
	held->next = sample->contents;
	sample->contents = held;
	(void)pthread_mutex_unlock(&sample->lock);

	sample_attributes(&status, node, &attr);
	error = userfs_answer_open(call, local, 0U, &attr);
	(void)close(local);

	/* A reply the kernel refused gets no RELEASE. */
	if (error != 0)
		sample_release(sample, node, content, USERFS_RELEASE_UNUSED, &attr);

	/* Succeeded: the call is answered. */
	return 0;
}

/* Gives the bytes of a range of a content. */
static int
sample_fetch(
	void *context,
	struct userfs_call *call,
	uint64_t node,
	uint64_t content,
	uint64_t offset,
	uint64_t length)
{
	struct sample *sample;
	struct sample_content *held;
	int error;

	(void)node;

	sample = context;
	(void)pthread_mutex_lock(&sample->lock);
	for (held = sample->contents; held != NULL; held = held->next) {
		if (held->content == content)
			break;
	}
	if (held != NULL)
		held->references++;
	(void)pthread_mutex_unlock(&sample->lock);
	if (held == NULL)
		return EIO;

	error = sample_fetch_units(sample, held, offset, length);
	sample_content_put(sample, held);
	if (error != 0)
		return error;

	(void)userfs_answer_done(call);

	/* Succeeded: the call is answered. */
	return 0;
}

/* Forgets a content that is no longer used. */
static void
sample_release(
	void *context,
	uint64_t node,
	uint64_t content,
	uint32_t flags,
	const struct userfs_attr *attr)
{
	struct sample *sample;
	struct sample_content **link;
	struct sample_content *held;

	(void)node;
	(void)flags;
	(void)attr;

	sample = context;
	held = NULL;
	(void)pthread_mutex_lock(&sample->lock);
	for (link = &sample->contents; *link != NULL; link = &(*link)->next) {
		if ((*link)->content == content) {
			held = *link;
			*link = held->next;
			break;
		}
	}
	(void)pthread_mutex_unlock(&sample->lock);

	if (held != NULL)
		sample_content_put(sample, held);
}

/* Gives the node number of a path, a new one the first time; 0 when there is no memory. */
static uint64_t
sample_number(
	struct sample *sample,
	const char *path,
	uint32_t type)
{
	struct sample_node *nodes;
	char *copy;
	size_t room;
	size_t i;
	uint64_t number;

	number = 0U;
	(void)pthread_mutex_lock(&sample->lock);

	for (i = 0U; i < sample->node_count; i++) {
		if (sample->nodes[i].type == type && strcmp(sample->nodes[i].path, path) == 0) {
			number = (uint64_t)i + 1U;
			break;
		}
	}

	if (number == 0U && sample->node_count == sample->node_room) {
		room = sample->node_room == 0U ? 64U : sample->node_room * 2U;
		nodes = realloc(sample->nodes, room * sizeof(*nodes));
		if (nodes != NULL) {
			sample->nodes = nodes;
			sample->node_room = room;
		}
	}

	if (number == 0U && sample->node_count < sample->node_room) {
		copy = strdup(path);
		if (copy != NULL) {
			sample->nodes[sample->node_count].path = copy;
			sample->nodes[sample->node_count].type = type;
			sample->node_count++;
			number = (uint64_t)sample->node_count;
		}
	}

	(void)pthread_mutex_unlock(&sample->lock);

	/* Reports the number, which is never given to another path. */
	return number;
}

/* Gives the path of a node number; the string is never freed. */
static int
sample_path(
	struct sample *sample,
	uint64_t node,
	const char **path,
	uint32_t *type)
{
	int error;

	error = ESTALE;
	(void)pthread_mutex_lock(&sample->lock);
	if (node >= 1U && node <= (uint64_t)sample->node_count) {
		*path = sample->nodes[node - 1U].path;
		*type = sample->nodes[node - 1U].type;
		error = 0;
	}
	(void)pthread_mutex_unlock(&sample->lock);

	/* Reports ESTALE for a number never given. */
	return error;
}

/* Makes the path of a name in a directory; ".." is the parent, which at the top is the top. */
static char *
sample_child(
	const char *parent,
	const char *name)
{
	const char *slash;
	char *path;
	size_t size;
	size_t length;

	if (strcmp(name, "..") == 0) {
		slash = strrchr(parent, '/');
		length = slash == NULL ? 0U : (size_t)(slash - parent);
		path = malloc(length + 1U);
		if (path != NULL) {
			memcpy(path, parent, length);
			path[length] = '\0';
		}
		return path;
	}

	if (strcmp(name, ".") == 0)
		return strdup(parent);

	size = strlen(parent) + strlen(name) + 2U;
	path = malloc(size);
	if (path != NULL)
		(void)snprintf(path, size, "%s%s%s", parent, parent[0] == '\0' ? "" : "/", name);

	/* Reports the path, or NULL with no memory. */
	return path;
}

/*
 * Opens the directory that holds the last component of a path, without
 * following a symbolic link on the way.  The top is "." in the source.
 */
static int
sample_open_parent(
	const struct sample *sample,
	const char *path,
	int *directory,
	const char **leaf)
{
	const char *start;
	const char *slash;
	char component[USERFS_NAME_MAX + 1U];
	size_t length;
	int current;
	int next;

	current = openat(sample->source, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (current < 0)
		return errno;

	start = path;
	for (;;) {
		slash = strchr(start, '/');
		if (slash == NULL)
			break;

		length = (size_t)(slash - start);
		if (length > USERFS_NAME_MAX) {
			(void)close(current);
			return ENAMETOOLONG;
		}
		memcpy(component, start, length);
		component[length] = '\0';

		next = openat(current, component, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (next < 0) {
			length = (size_t)errno;
			(void)close(current);
			return (int)length;
		}
		(void)close(current);
		current = next;
		start = slash + 1;
	}

	*directory = current;
	*leaf = start[0] == '\0' ? "." : start;

	/* Succeeded: the caller closes the directory. */
	return 0;
}

/* Opens a path of the source without following a symbolic link. */
static int
sample_open_path(
	const struct sample *sample,
	const char *path,
	int flags,
	int *descriptor)
{
	const char *leaf;
	int directory;
	int opened;
	int error;

	error = sample_open_parent(sample, path, &directory, &leaf);
	if (error != 0)
		return error;

	opened = openat(directory, leaf, flags | O_NOFOLLOW | O_CLOEXEC);
	error = opened < 0 ? errno : 0;
	(void)close(directory);
	if (error != 0)
		return error;

	/* Succeeded: the caller closes the descriptor. */
	*descriptor = opened;
	return 0;
}

/* Reads the status of a regular file or a directory of the source; others are not shown. */
static int
sample_stat(
	const struct sample *sample,
	const char *path,
	struct stat *status)
{
	const char *leaf;
	int directory;
	int error;

	error = sample_open_parent(sample, path, &directory, &leaf);
	if (error != 0)
		return error;

	error = 0;
	if (fstatat(directory, leaf, status, AT_SYMLINK_NOFOLLOW) != 0)
		error = errno;
	(void)close(directory);
	if (error != 0)
		return error;

	if (!S_ISREG(status->st_mode) && !S_ISDIR(status->st_mode))
		return ENOENT;

	/* Succeeded: the path is a file the mount shows. */
	return 0;
}

/* Fills the attributes of a node from the status of its source. */
static void
sample_attributes(
	const struct stat *status,
	uint64_t node,
	struct userfs_attr *attr)
{
	memset(attr, 0, sizeof(*attr));
	attr->node = node;
	attr->size = (uint64_t)status->st_size;
	attr->blocks = (uint64_t)status->st_blocks;
	attr->atime = (int64_t)status->st_atim.tv_sec;
	attr->mtime = (int64_t)status->st_mtim.tv_sec;
	attr->ctime = (int64_t)status->st_ctim.tv_sec;
	attr->atime_nsec = (uint32_t)status->st_atim.tv_nsec;
	attr->mtime_nsec = (uint32_t)status->st_mtim.tv_nsec;
	attr->ctime_nsec = (uint32_t)status->st_ctim.tv_nsec;
	attr->mode = (uint32_t)(status->st_mode & (S_IFMT | 0777));
	attr->nlink = (uint32_t)status->st_nlink;
}

/* Writes the names of a directory's files and directories into a list. */
static int
sample_list(
	struct sample *sample,
	const char *path,
	DIR *stream,
	struct userfs_list *list)
{
	const struct dirent *entry;
	struct stat status;
	uint64_t node;
	char *child;
	int dot;
	int error;

	for (;;) {
		errno = 0;
		entry = readdir(stream);
		if (entry == NULL)
			break;

		dot = strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0;
		if (dot != 0)
			continue;

		/* A name that went away meanwhile is left out. */
		if (fstatat(dirfd(stream), entry->d_name, &status, AT_SYMLINK_NOFOLLOW) != 0)
			continue;
		if (!S_ISREG(status.st_mode) && !S_ISDIR(status.st_mode))
			continue;

		child = sample_child(path, entry->d_name);
		if (child == NULL)
			return EIO;
		node = sample_number(sample, child, (uint32_t)(status.st_mode & S_IFMT));
		free(child);
		if (node == 0U)
			return EIO;

		error = userfs_list_add(list, node, (uint32_t)(status.st_mode & S_IFMT), entry->d_name);
		if (error != 0)
			return error;
	}

	/* Reports a directory that could not be read to its end. */
	return errno;
}

/* Makes a new unlinked file of the given size for a content. */
static int
sample_temporary(
	const struct sample *sample,
	off_t size,
	int *descriptor)
{
	char *path;
	size_t length;
	int local;
	int error;

	length = strlen(sample->cache) + sizeof(SAMPLE_CACHE_TEMPLATE);
	path = malloc(length);
	if (path == NULL)
		return EIO;
	(void)snprintf(path, length, "%s%s", sample->cache, SAMPLE_CACHE_TEMPLATE);

	local = mkstemp(path);
	if (local < 0) {
		error = errno;
		free(path);
		return error;
	}

	error = 0;
	if (unlink(path) != 0 || ftruncate(local, size) != 0)
		error = errno;
	free(path);
	if (error != 0) {
		(void)close(local);
		return error;
	}

	/* Succeeded: the caller closes the descriptor. */
	*descriptor = local;
	return 0;
}

/* Drops a reference of a content and closes its source with the last one. */
static void
sample_content_put(
	struct sample *sample,
	struct sample_content *content)
{
	unsigned left;

	(void)pthread_mutex_lock(&sample->lock);
	left = --content->references;
	(void)pthread_mutex_unlock(&sample->lock);

	if (left != 0U)
		return;

	(void)close(content->source);
	free(content);
}

/* Reads a range from the source a unit at a time and fills it. */
static int
sample_fetch_units(
	struct sample *sample,
	const struct sample_content *content,
	uint64_t offset,
	uint64_t length)
{
	struct timespec pause;
	unsigned char *buffer;
	uint64_t position;
	uint64_t end;
	size_t count;
	size_t done;
	ssize_t got;
	int failed;
	int error;

	buffer = malloc(USERFS_UNIT);
	if (buffer == NULL)
		return EIO;

	error = 0;
	end = offset + length;
	for (position = offset; position < end && error == 0; position += count) {
		count = USERFS_UNIT;
		if (end - position < (uint64_t)count)
			count = (size_t)(end - position);

		if (sample->delay_usec != 0UL) {
			pause.tv_sec = (time_t)(sample->delay_usec / 1000000UL);
			pause.tv_nsec = (long)(sample->delay_usec % 1000000UL) * 1000L;
			(void)nanosleep(&pause, NULL);
		}

		/* The failures asked for, spread over the units, stand for a network that is down. */
		(void)pthread_mutex_lock(&sample->lock);
		failed = sample->units++ % 100UL < sample->failures;
		(void)pthread_mutex_unlock(&sample->lock);
		if (failed != 0) {
			error = ENETUNREACH;
			break;
		}

		for (done = 0U; done < count; done += (size_t)got) {
			got = pread(content->source, buffer + done, count - done, (off_t)(position + done));
			if (got < 0 && errno == EINTR) {
				got = 0;
				continue;
			}
			if (got <= 0) {
				/* The source grew shorter than it was when the content was opened. */
				error = EIO;
				break;
			}
		}
		if (error == 0)
			error = userfs_fill(sample->session, content->content, position, buffer, count);
	}

	free(buffer);

	/* Reports 0 once the whole range is filled. */
	return error;
}

/*
 * Prepares the directory to mount on: it must be empty, and is made
 * unwritable so that nothing is put in it while nothing is mounted.  A mount
 * an earlier daemon left, which answers no more, is taken over.
 */
static int
sample_mount_point(
	const char *directory)
{
	const struct dirent *entry;
	DIR *stream;
	int names;
	int dot;
	int error;

	stream = opendir(directory);
	if (stream == NULL)
		return errno == EIO ? 0 : errno;

	names = 0;
	for (;;) {
		errno = 0;
		entry = readdir(stream);
		if (entry == NULL)
			break;
		dot = strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0;
		if (dot == 0)
			names = 1;
	}
	error = errno;
	(void)closedir(stream);

	if (error != 0)
		return error == EIO ? 0 : error;
	if (names != 0)
		return ENOTEMPTY;

	/* The mode is a protection only; a directory that cannot take it can still be mounted on. */
	(void)chmod(directory, 0500);

	/* Succeeded: the directory can be mounted on. */
	return 0;
}

/* Serves requests until told to end, or until the mount is gone. */
static void *
sample_serve(
	void *argument)
{
	struct sample *sample;
	struct pollfd descriptors[2];
	int error;

	sample = argument;
	for (;;) {
		descriptors[0].fd = userfs_session_descriptor(sample->session);
		descriptors[0].events = POLLIN;
		descriptors[0].revents = 0;
		descriptors[1].fd = sample->wake[0];
		descriptors[1].events = POLLIN;
		descriptors[1].revents = 0;
		if (poll(descriptors, 2U, -1) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (descriptors[1].revents != 0)
			return NULL;

		/* Another thread may have taken the request that woke this one. */
		error = userfs_session_serve(sample->session);
		if (error == 0 || error == EAGAIN || error == EINTR)
			continue;
		break;
	}

	/* The mount is gone, or the channel fails: the whole daemon ends. */
	(void)kill(getpid(), SIGTERM);
	return NULL;
}

/* Reads a decimal option value of at most maximum. */
static int
sample_number_option(
	const char *text,
	unsigned long maximum,
	unsigned long *result)
{
	char *end;
	unsigned long value;

	if (text[0] < '0' || text[0] > '9')
		return EINVAL;
	errno = 0;
	value = strtoul(text, &end, 10);
	if (errno != 0 || *end != '\0' || value > maximum)
		return EINVAL;

	/* Succeeded. */
	*result = value;
	return 0;
}

/* Prints how the program is run. */
static void
sample_usage(void)
{
	fprintf(stderr,
	    "usage: userfs-sample [-r] [-d microseconds] [-f failures] [-t threads] source directory\n"
	    "The local files are made in TMPDIR, or /tmp.  On live media, where the root is an\n"
	    "overlay, set TMPDIR to a directory on tmpfs.\n");
}

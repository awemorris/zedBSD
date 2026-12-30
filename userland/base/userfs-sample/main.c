/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * userfs-sample: a file system made with libuserfs, which treats the tree
 * under a source directory as if it were far away.  Attributes and lists are
 * answered from the source, and the bytes of a file are copied into its local
 * file, in the cache directory, only when they are read.
 *
 * Changes of names and attributes go to the source at once.  Before the bytes
 * of a file change, the change is recorded in the cache directory; when the
 * file is closed, the local file is copied over its source.  A change a
 * daemon left behind is put back right after the next mount (journal.h).
 *
 * The source is only walked with openat() and O_NOFOLLOW, one component at a
 * time, so that nothing outside it is shown.  Node numbers are given to paths
 * once and never used again: a removed or replaced file keeps its number, and
 * a new file of the same name gets another one.
 *
 * The kernel still knows the numbers of a daemon that died when the next one
 * takes its mount over, and knows a directory by its number alone.  So each
 * number is written into a table of the cache directory before it is answered
 * (journal.h), and the next daemon of the same boot gives the same ones.  A
 * daemon without that table begins at a number no earlier one has given.
 * The source is changed before the table is, so a daemon that dies between the
 * two leaves the number of a path that is gone, which a new file of that name
 * then takes; no content is open across a takeover, so none is shown as
 * another.
 *
 * Locks: receive orders the taking of requests, so that the OPEN after a
 * RELEASE of the same node waits for it; names is held over a check and
 * change of the source and of the record; lock guards the tables.  They are
 * taken in this order.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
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
#include "journal.h"

/* The threads that serve unless -t says otherwise, and the most it may say. */
#define SAMPLE_THREADS			4U
#define SAMPLE_THREADS_MAX		64U

/* How long a mount left busy by an earlier daemon is waited for. */
#define SAMPLE_WAIT_SECONDS		10U

/* The name of a new local file, after the cache directory. */
#define SAMPLE_CACHE_TEMPLATE		"/" JOURNAL_CACHE_PREFIX "XXXXXX"

/* The file the value of this boot is kept in, unless -b says otherwise. */
#define SAMPLE_BOOT_FORMAT		"/run/user/%lu/userfs-sample.boot"

/*
 * A path of the source, which owns the node number of its index (sample_node).
 * A dead one whose last.node is 0 is known only as gone, from the table.
 */
struct sample_node {
	char *path;				/* relative to the source; "" is its top */
	uint32_t type;				/* S_IFREG or S_IFDIR */
	int dead;				/* removed or replaced: the number is not given again */
	unsigned releasing;			/* RELEASEs of its contents under way */
	struct userfs_attr last;		/* what a dead node had */
	struct timespec copied;			/* the change time the last copy back left in the source */
	struct timespec shown;			/* the one its RELEASE gave, shown instead */
};

/* A content the kernel uses: the source file its bytes are read from, and its local file. */
struct sample_content {
	struct sample_content *next;
	uint64_t content;
	uint64_t node;
	int source;				/* -1 when it began empty */
	int local;
	char cache[32];				/* the local file's name; "" once unlinked */
	int modifying;				/* the record says it changes */
	int releasing;				/* its RELEASE is under way */
	struct timespec late[2];		/* the times a SETATTR gave since then; UTIME_OMIT for none */
	unsigned references;			/* the list, and each fetch */
};

/* The daemon. */
struct sample {
	int source;				/* the source directory */
	const char *cache;			/* where the local files are made */
	int readonly;
	struct journal *journal;		/* NULL when read-only */
	char boot[JOURNAL_BOOT_LENGTH + 1U];
	unsigned long delay_usec;		/* per unit fetched */
	unsigned failures;			/* of 100 units */
	struct userfs_session *session;
	int wake[2];				/* a byte here ends the serving threads */
	pthread_mutex_t receive;		/* of taking a request */
	pthread_key_t receiving;		/* set while this thread holds receive */
	pthread_mutex_t names;			/* of changes of the source and the record */
	pthread_cond_t released;		/* with lock: a node's releasing went down */

	pthread_mutex_t lock;			/* of what follows */
	struct sample_node *nodes;
	size_t node_count;
	size_t node_room;
	uint64_t first;				/* the number of index 0, but for the root's */
	int numbers;				/* the table of node numbers; -1 when none is kept */
	struct sample_content *contents;
	unsigned long units;			/* the units fetched so far */
};

static int sample_lookup(void *context, struct userfs_call *call, uint64_t directory, const char *name);
static int sample_getattr(void *context, struct userfs_call *call, uint64_t node);
static int sample_setattr(void *context, struct userfs_call *call, uint64_t node, uint32_t flags,
    const struct userfs_attr *attr);
static int sample_modify(void *context, struct userfs_call *call, uint64_t node, uint64_t content);
static int sample_sync(void *context, struct userfs_call *call, uint64_t node, uint64_t content);
static int sample_create(void *context, struct userfs_call *call, uint64_t directory, const char *name, uint32_t mode);
static int sample_mkdir(void *context, struct userfs_call *call, uint64_t directory, const char *name, uint32_t mode);
static int sample_unlink(void *context, struct userfs_call *call, uint64_t directory, const char *name);
static int sample_rmdir(void *context, struct userfs_call *call, uint64_t directory, const char *name);
static int sample_rename(void *context, struct userfs_call *call, uint64_t from, const char *name, uint64_t to,
    const char *new_name, uint32_t flags);
static int sample_opendir(void *context, struct userfs_call *call, uint64_t node);
static int sample_open(void *context, struct userfs_call *call, uint64_t node, uint64_t content, uint32_t flags);
static int sample_fetch(void *context, struct userfs_call *call, uint64_t node, uint64_t content, uint64_t offset,
    uint64_t length);
static void sample_release(void *context, uint64_t node, uint64_t content, uint32_t flags, const struct userfs_attr *attr);
static void sample_received(struct sample *sample);
static int sample_hidden(const char *name);
static uint64_t sample_number(struct sample *sample, const char *path, uint32_t type);
static int sample_reserve(struct sample *sample);
static void sample_note(struct sample *sample, size_t index);
static void sample_numbers_load(struct sample *sample);
static void sample_numbers_drop(struct sample *sample, int error);
static struct sample_node *sample_node(const struct sample *sample, uint64_t node);
static int sample_path(struct sample *sample, uint64_t node, char *path, size_t room, uint32_t *type, int *dead);
static char *sample_child(const char *parent, const char *name);
static int sample_child_of(struct sample *sample, uint64_t directory, const char *name, char *path, size_t room);
static struct sample_content *sample_content_find(struct sample *sample, uint64_t content);
static void sample_overlay(struct sample *sample, uint64_t node, struct userfs_attr *attr);
static int sample_record(struct sample *sample, const struct sample_content *content, const char *path, int modifying);
static uint64_t sample_forget(struct sample *sample, const char *path, const struct stat *status,
    struct userfs_attr *attr);
static void sample_move(struct sample *sample, const char *from, const char *to);
static int sample_remove(struct sample *sample, struct userfs_call *call, uint64_t directory, const char *name,
    int flag);
static void sample_copy_back(struct sample *sample, struct sample_content *content, const struct userfs_attr *attr);
static int sample_open_path(const struct sample *sample, const char *path, int flags, int *descriptor);
static int sample_open_parent(const struct sample *sample, const char *path, int *directory, const char **leaf);
static int sample_make(struct sample *sample, struct userfs_call *call, uint64_t directory, const char *name,
    uint32_t mode, int folder);
static int sample_stat(const struct sample *sample, const char *path, struct stat *status);
static void sample_attributes(const struct stat *status, uint64_t node, struct userfs_attr *attr);
static int sample_list(struct sample *sample, const char *path, DIR *stream, struct userfs_list *list);
static int sample_temporary(const struct sample *sample, off_t size, struct sample_content *content);
static void sample_content_put(struct sample *sample, struct sample_content *content);
static int sample_fetch_units(struct sample *sample, const struct sample_content *content, uint64_t offset, uint64_t length);
static int sample_mount_point(const char *directory);
static void *sample_serve(void *argument);
static int sample_number_option(const char *text, unsigned long maximum, unsigned long *result);
static void sample_usage(void);

static const struct userfs_operations sample_operations = {
	.lookup = sample_lookup,
	.getattr = sample_getattr,
	.setattr = sample_setattr,
	.opendir = sample_opendir,
	.open = sample_open,
	.fetch = sample_fetch,
	.modify = sample_modify,
	.sync = sample_sync,
	.create = sample_create,
	.mkdir = sample_mkdir,
	.unlink = sample_unlink,
	.rmdir = sample_rmdir,
	.rename = sample_rename,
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
	const char *boot_path;
	char default_boot[64];
	char here[PATH_MAX];
	char cache_path[2U * PATH_MAX];
	struct timespec now;
	sigset_t signals;
	int flags;
	int option;
	int received;
	int error;

	threads_wanted = SAMPLE_THREADS;
	sample.numbers = -1;
	cache = NULL;
	boot_path = NULL;
	while ((option = getopt(argc, argv, "rc:b:d:f:t:")) != -1) {
		switch (option) {
		case 'r':
			sample.readonly = 1;
			break;
		case 'c':
			cache = optarg;
			break;
		case 'b':
			boot_path = optarg;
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
	if (argc - optind != 2 || (cache == NULL && sample.readonly == 0)) {
		sample_usage();
		return 2;
	}
	mount_point = argv[optind + 1];

	if (cache == NULL) {
		cache = getenv("TMPDIR");
		if (cache == NULL || cache[0] == '\0')
			cache = "/tmp";
	}

	/* The daemon leaves the directory it was started in, so the path must not depend on it. */
	if (cache[0] != '/') {
		if (getcwd(here, sizeof(here)) == NULL) {
			fprintf(stderr, "userfs-sample: %s: %s\n", cache, strerror(errno));
			return 1;
		}
		(void)snprintf(cache_path, sizeof(cache_path), "%s/%s", here, cache);
		cache = cache_path;
	}
	sample.cache = cache;

	error = pthread_mutex_init(&sample.lock, NULL);
	if (error == 0)
		error = pthread_mutex_init(&sample.receive, NULL);
	if (error == 0)
		error = pthread_mutex_init(&sample.names, NULL);
	if (error == 0)
		error = pthread_cond_init(&sample.released, NULL);
	if (error == 0)
		error = pthread_key_create(&sample.receiving, NULL);
	if (error != 0) {
		fprintf(stderr, "userfs-sample: %s\n", strerror(error));
		return 1;
	}

	sample.source = open(argv[optind], O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (sample.source < 0) {
		fprintf(stderr, "userfs-sample: %s: %s\n", argv[optind], strerror(errno));
		return 1;
	}

	if (sample.readonly == 0) {
		if (boot_path == NULL) {
			(void)snprintf(default_boot, sizeof(default_boot), SAMPLE_BOOT_FORMAT, (unsigned long)getuid());
			boot_path = default_boot;
		}

		/* A value that cannot be kept makes the next daemon treat this one as a stopped machine. */
		error = journal_boot(boot_path, sample.boot);
		if (error != 0)
			fprintf(stderr, "userfs-sample: %s: %s\n", boot_path, strerror(error));
		error = journal_open(sample.cache, &sample.journal);
		if (error != 0) {
			fprintf(stderr, "userfs-sample: %s: %s\n", sample.cache, strerror(error));
			return 1;
		}
	}

	/*
	 * The microseconds since the boot are past every number an earlier daemon of this boot gave;
	 * a table of its numbers takes the place of this below.
	 */
	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
		fprintf(stderr, "userfs-sample: %s\n", strerror(errno));
		return 1;
	}
	sample.first = (uint64_t)now.tv_sec * 1000000U + (uint64_t)now.tv_nsec / 1000U + USERFS_ROOT_NODE;

	/* The top of the source is the root node. */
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
	options.flags = sample.readonly != 0 ? USERFS_MOUNT_READONLY : 0U;
	options.wait_seconds = SAMPLE_WAIT_SECONDS;
	error = userfs_session_open(&options, &sample_operations, &sample, &sample.session);
	if (error != 0) {
		fprintf(stderr, "userfs-sample: cannot mount on %s: %s\n", mount_point, strerror(error));
		return 1;
	}

	/* A daemon standing in its own mount would keep it from being unmounted at the end. */
	if (chdir("/") != 0)
		fprintf(stderr, "userfs-sample: /: %s\n", strerror(errno));

	/* Once mounted, no earlier daemon adds to its table, and no request is answered before it is read. */
	if (sample.journal != NULL)
		sample_numbers_load(&sample);

	/* Once mounted, nothing writes what an earlier daemon left, and nothing is served before it is back. */
	if (sample.journal != NULL) {
		error = journal_recover(sample.journal, sample.source, sample.cache, sample.boot);
		if (error != 0)
			fprintf(stderr, "userfs-sample: not every change could be put back: %s\n", strerror(error));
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
	journal_close(sample.journal);
	if (sample.numbers >= 0)
		(void)close(sample.numbers);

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
	char path[PATH_MAX];
	uint64_t node;
	int error;

	sample = context;
	sample_received(sample);
	if (sample_hidden(name) != 0)
		return ENOENT;

	error = sample_child_of(sample, directory, name, path, sizeof(path));
	if (error == 0)
		error = sample_stat(sample, path, &status);
	if (error != 0)
		return error;
	node = sample_number(sample, path, (uint32_t)(status.st_mode & S_IFMT));
	if (node == 0U)
		return EIO;

	sample_attributes(&status, node, &attr);
	sample_overlay(sample, node, &attr);
	(void)userfs_answer_attr(call, &attr);

	/* Succeeded: the call is answered. */
	return 0;
}

/* Answers the attributes of a node; a removed one has what it had. */
static int
sample_getattr(
	void *context,
	struct userfs_call *call,
	uint64_t node)
{
	struct sample *sample;
	struct userfs_attr attr;
	struct stat status;
	char path[PATH_MAX];
	uint32_t type;
	int dead;
	int error;

	sample = context;
	sample_received(sample);
	error = sample_path(sample, node, path, sizeof(path), &type, &dead);
	if (error != 0)
		return error;

	if (dead != 0) {
		(void)pthread_mutex_lock(&sample->lock);
		attr = sample_node(sample, node)->last;
		(void)pthread_mutex_unlock(&sample->lock);
	} else {
		/* A path that is gone, or is now another kind of file, is a node that is gone. */
		error = sample_stat(sample, path, &status);
		if (error == ENOENT || (error == 0 && (uint32_t)(status.st_mode & S_IFMT) != type))
			return ESTALE;
		if (error != 0)
			return error;
		sample_attributes(&status, node, &attr);
	}

	sample_overlay(sample, node, &attr);
	(void)userfs_answer_attr(call, &attr);

	/* Succeeded: the call is answered. */
	return 0;
}

/* Changes the mode or the times of a source file, and of the local file in use. */
static int
sample_setattr(
	void *context,
	struct userfs_call *call,
	uint64_t node,
	uint32_t flags,
	const struct userfs_attr *attr)
{
	struct sample *sample;
	struct sample_content *content;
	struct sample_node *known;
	struct userfs_attr answer;
	struct timespec times[2];
	struct stat status;
	const char *leaf;
	char path[PATH_MAX];
	uint32_t type;
	int directory;
	int dead;
	int error;

	sample = context;
	sample_received(sample);

	times[0].tv_sec = 0;
	times[0].tv_nsec = UTIME_OMIT;
	times[1] = times[0];
	if ((flags & USERFS_SET_ATIME) != 0U) {
		times[0].tv_sec = (time_t)attr->atime;
		times[0].tv_nsec = (long)attr->atime_nsec;
	}
	if ((flags & USERFS_SET_MTIME) != 0U) {
		times[1].tv_sec = (time_t)attr->mtime;
		times[1].tv_nsec = (long)attr->mtime_nsec;
	}

	(void)pthread_mutex_lock(&sample->names);
	error = sample_path(sample, node, path, sizeof(path), &type, &dead);

	/* A removed file has only what it had, which takes the change. */
	if (error == 0 && dead != 0) {
		(void)pthread_mutex_lock(&sample->lock);
		known = sample_node(sample, node);
		if ((flags & USERFS_SET_MODE) != 0U)
			known->last.mode = (known->last.mode & S_IFMT) | (attr->mode & 0777U);
		if ((flags & USERFS_SET_MTIME) != 0U) {
			known->last.mtime = attr->mtime;
			known->last.mtime_nsec = attr->mtime_nsec;
		}
		answer = known->last;
		(void)pthread_mutex_unlock(&sample->lock);
	}

	if (error == 0 && dead == 0) {
		error = sample_open_parent(sample, path, &directory, &leaf);
		if (error == 0) {
			if ((flags & USERFS_SET_MODE) != 0U && fchmodat(directory, leaf, (mode_t)(attr->mode & 0777U), 0) != 0)
				error = errno;
			if (error == 0 && (flags & (USERFS_SET_ATIME | USERFS_SET_MTIME)) != 0U &&
			    utimensat(directory, leaf, times, AT_SYMLINK_NOFOLLOW) != 0)
				error = errno;
			(void)close(directory);
		}
		if (error == 0)
			error = sample_stat(sample, path, &status);
		if (error == 0)
			sample_attributes(&status, node, &answer);
	}

	/*
	 * The local file holds the time the node shows while it is in use.  The
	 * copy back of a RELEASE may have begun, and takes these times at its end.
	 */
	if (error == 0 && (flags & (USERFS_SET_ATIME | USERFS_SET_MTIME)) != 0U) {
		(void)pthread_mutex_lock(&sample->lock);
		for (content = sample->contents; content != NULL; content = content->next) {
			if (content->node != node || content->modifying == 0)
				continue;
			if ((flags & USERFS_SET_MTIME) != 0U)
				(void)futimens(content->local, times);
			if (content->releasing == 0)
				continue;
			if ((flags & USERFS_SET_ATIME) != 0U)
				content->late[0] = times[0];
			if ((flags & USERFS_SET_MTIME) != 0U)
				content->late[1] = times[1];
		}
		(void)pthread_mutex_unlock(&sample->lock);
	}
	(void)pthread_mutex_unlock(&sample->names);
	if (error != 0)
		return error;

	sample_overlay(sample, node, &answer);
	(void)userfs_answer_attr(call, &answer);

	/* Succeeded: the call is answered. */
	return 0;
}

/* Records that a file is about to change, before the kernel writes it. */
static int
sample_modify(
	void *context,
	struct userfs_call *call,
	uint64_t node,
	uint64_t content)
{
	struct sample *sample;
	struct sample_content *held;
	char path[PATH_MAX];
	uint32_t type;
	int dead;
	int error;

	sample = context;
	sample_received(sample);
	held = sample_content_find(sample, content);
	if (held == NULL)
		return EIO;

	/* The local file holds every byte now; it is made durable before the record says so. */
	error = 0;
	if (fsync(held->local) != 0)
		error = errno;

	(void)pthread_mutex_lock(&sample->names);
	if (error == 0)
		error = sample_path(sample, node, path, sizeof(path), &type, &dead);

	/* A removed file is never copied back, so nothing is recorded for it. */
	if (error == 0 && dead == 0)
		error = sample_record(sample, held, path, 1);
	if (error == 0 && dead == 0)
		held->modifying = 1;
	(void)pthread_mutex_unlock(&sample->names);
	sample_content_put(sample, held);
	if (error != 0)
		return error;

	(void)userfs_answer_done(call);

	/* Succeeded: the call is answered. */
	return 0;
}

/* Makes what was answered survive a power failure; the record already does. */
static int
sample_sync(
	void *context,
	struct userfs_call *call,
	uint64_t node,
	uint64_t content)
{
	struct sample *sample;
	struct sample_content *held;
	char path[PATH_MAX];
	uint32_t type;
	int descriptor;
	int dead;
	int error;

	sample = context;
	sample_received(sample);

	error = 0;
	held = sample_content_find(sample, content);
	if (held != NULL) {
		if (fsync(held->local) != 0)
			error = errno;
		sample_content_put(sample, held);
	} else {
		/* A directory, or a file with no content: its place in the source. */
		error = sample_path(sample, node, path, sizeof(path), &type, &dead);
		if (error == 0 && dead == 0) {
			error = sample_open_path(sample, path, O_RDONLY, &descriptor);
			if (error == 0) {
				if (fsync(descriptor) != 0)
					error = errno;
				(void)close(descriptor);
			}
		}
	}
	if (error != 0)
		return error;

	(void)userfs_answer_done(call);

	/* Succeeded: the call is answered. */
	return 0;
}

/* Makes a new file or directory in the source. */
static int
sample_make(
	struct sample *sample,
	struct userfs_call *call,
	uint64_t directory,
	const char *name,
	uint32_t mode,
	int folder)
{
	struct userfs_attr attr;
	struct stat status;
	const char *leaf;
	char path[PATH_MAX];
	uint64_t node;
	int parent;
	int made;
	int error;

	if (sample_hidden(name) != 0)
		return EINVAL;

	(void)pthread_mutex_lock(&sample->names);
	error = sample_child_of(sample, directory, name, path, sizeof(path));
	parent = -1;
	if (error == 0)
		error = sample_open_parent(sample, path, &parent, &leaf);
	if (error == 0 && folder != 0 && mkdirat(parent, leaf, (mode_t)(mode & 0777U)) != 0)
		error = errno;
	if (error == 0 && folder == 0) {
		made = openat(parent, leaf, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, (mode_t)(mode & 0777U));
		if (made < 0)
			error = errno;
		else
			(void)close(made);
	}
	if (error == 0 && fsync(parent) != 0)
		error = errno;
	if (parent >= 0)
		(void)close(parent);
	if (error == 0)
		error = sample_stat(sample, path, &status);
	node = 0U;
	if (error == 0) {
		node = sample_number(sample, path, (uint32_t)(status.st_mode & S_IFMT));
		if (node == 0U)
			error = EIO;
	}
	(void)pthread_mutex_unlock(&sample->names);
	if (error != 0)
		return error;

	sample_attributes(&status, node, &attr);
	(void)userfs_answer_attr(call, &attr);

	/* Succeeded: the call is answered. */
	return 0;
}

/* Makes a new, empty file. */
static int
sample_create(
	void *context,
	struct userfs_call *call,
	uint64_t directory,
	const char *name,
	uint32_t mode)
{
	struct sample *sample;
	int error;

	sample = context;
	sample_received(sample);
	error = sample_make(sample, call, directory, name, mode, 0);

	/* Reports 0 once the call is answered. */
	return error;
}

/* Makes a new directory. */
static int
sample_mkdir(
	void *context,
	struct userfs_call *call,
	uint64_t directory,
	const char *name,
	uint32_t mode)
{
	struct sample *sample;
	int error;

	sample = context;
	sample_received(sample);
	error = sample_make(sample, call, directory, name, mode, 1);

	/* Reports 0 once the call is answered. */
	return error;
}

/* Removes a file. */
static int
sample_unlink(
	void *context,
	struct userfs_call *call,
	uint64_t directory,
	const char *name)
{
	struct sample *sample;
	int error;

	sample = context;
	sample_received(sample);
	error = sample_remove(sample, call, directory, name, 0);

	/* Reports 0 once the call is answered. */
	return error;
}

/* Removes an empty directory. */
static int
sample_rmdir(
	void *context,
	struct userfs_call *call,
	uint64_t directory,
	const char *name)
{
	struct sample *sample;
	int error;

	sample = context;
	sample_received(sample);
	error = sample_remove(sample, call, directory, name, AT_REMOVEDIR);

	/* Reports 0 once the call is answered. */
	return error;
}

/* Removes a name of the source; its node keeps its number and what it had. */
static int
sample_remove(
	struct sample *sample,
	struct userfs_call *call,
	uint64_t directory,
	const char *name,
	int flag)
{
	struct userfs_attr attr;
	struct stat status;
	const char *leaf;
	char path[PATH_MAX];
	uint64_t node;
	int parent;
	int error;

	(void)pthread_mutex_lock(&sample->names);
	error = sample_child_of(sample, directory, name, path, sizeof(path));
	if (error == 0)
		error = sample_stat(sample, path, &status);
	parent = -1;
	if (error == 0)
		error = sample_open_parent(sample, path, &parent, &leaf);
	if (error == 0 && unlinkat(parent, leaf, flag) != 0)
		error = errno == EEXIST ? ENOTEMPTY : errno;
	if (error == 0 && fsync(parent) != 0)
		error = errno;
	if (parent >= 0)
		(void)close(parent);
	node = 0U;
	if (error == 0) {
		node = sample_forget(sample, path, &status, &attr);
		if (node == 0U)
			error = EIO;
	}
	(void)pthread_mutex_unlock(&sample->names);
	if (error != 0)
		return error;

	(void)userfs_answer_attr(call, &attr);

	/* Succeeded: the call is answered. */
	return 0;
}

/* Moves a name of the source, replacing what was there unless NOREPLACE says not. */
static int
sample_rename(
	void *context,
	struct userfs_call *call,
	uint64_t from,
	const char *name,
	uint64_t to,
	const char *new_name,
	uint32_t flags)
{
	struct sample *sample;
	struct userfs_attr attr;
	struct userfs_attr gone;
	struct stat status;
	struct stat target;
	const char *leaf;
	const char *new_leaf;
	char path[PATH_MAX];
	char new_path[PATH_MAX];
	uint64_t moved;
	uint64_t replaced;
	int directory;
	int new_directory;
	int taken;
	int same;
	int error;

	sample = context;
	sample_received(sample);
	if (sample_hidden(name) != 0 || sample_hidden(new_name) != 0)
		return EINVAL;

	/* The check and the change are one step under names. */
	(void)pthread_mutex_lock(&sample->names);
	error = sample_child_of(sample, from, name, path, sizeof(path));
	if (error == 0)
		error = sample_child_of(sample, to, new_name, new_path, sizeof(new_path));
	if (error == 0)
		error = sample_stat(sample, path, &status);
	taken = 0;
	if (error == 0) {
		taken = sample_stat(sample, new_path, &target) == 0;
		if (taken != 0 && (flags & USERFS_RENAME_NOREPLACE) != 0U)
			error = EEXIST;
	}
	same = error == 0 && strcmp(path, new_path) == 0;

	directory = -1;
	new_directory = -1;
	if (error == 0)
		error = sample_open_parent(sample, path, &directory, &leaf);
	if (error == 0)
		error = sample_open_parent(sample, new_path, &new_directory, &new_leaf);
	if (error == 0 && renameat(directory, leaf, new_directory, new_leaf) != 0)
		error = errno == EEXIST ? ENOTEMPTY : errno;
	if (error == 0 && (fsync(directory) != 0 || fsync(new_directory) != 0))
		error = errno;
	if (directory >= 0)
		(void)close(directory);
	if (new_directory >= 0)
		(void)close(new_directory);

	replaced = 0U;
	moved = 0U;
	if (error == 0) {
		moved = sample_number(sample, path, (uint32_t)(status.st_mode & S_IFMT));
		if (moved == 0U)
			error = EIO;
	}
	if (error == 0 && same == 0 && taken != 0)
		replaced = sample_forget(sample, new_path, &target, &gone);
	if (error == 0 && same == 0)
		sample_move(sample, path, new_path);
	if (error == 0)
		error = sample_stat(sample, new_path, &status);
	(void)pthread_mutex_unlock(&sample->names);
	if (error != 0)
		return error;

	sample_attributes(&status, moved, &attr);
	sample_overlay(sample, moved, &attr);
	(void)userfs_answer_rename(call, &attr, replaced, 0U);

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
	char path[PATH_MAX];
	uint32_t type;
	DIR *stream;
	int descriptor;
	int dead;
	int error;

	sample = context;
	sample_received(sample);
	error = sample_path(sample, node, path, sizeof(path), &type, &dead);
	if (error == 0 && dead != 0)
		error = ESTALE;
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

/*
 * Makes the local file of a new content: of the source file's size, or empty
 * for a truncating OPEN.  It waits for the RELEASEs of the node under way, so
 * that a copy back is over before the source is read again.
 */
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
	char path[PATH_MAX];
	uint32_t type;
	int truncate;
	int dead;
	int error;

	sample = context;
	sample_received(sample);
	(void)pthread_mutex_lock(&sample->lock);
	while (sample_node(sample, node) != NULL && sample_node(sample, node)->releasing != 0U)
		(void)pthread_cond_wait(&sample->released, &sample->lock);
	(void)pthread_mutex_unlock(&sample->lock);

	error = sample_path(sample, node, path, sizeof(path), &type, &dead);
	if (error == 0 && dead != 0)
		error = ESTALE;
	if (error != 0)
		return error;

	truncate = (flags & USERFS_OPEN_TRUNCATE) != 0U;
	held = calloc(1U, sizeof(*held));
	if (held == NULL)
		return EIO;
	held->content = content;
	held->node = node;
	held->source = -1;
	held->local = -1;
	held->references = 1U;

	/* The source file stays open, so a content reads one file even if it is replaced. */
	if (truncate == 0) {
		error = sample_open_path(sample, path, O_RDONLY, &held->source);
		if (error == 0 && fstat(held->source, &status) != 0)
			error = errno;
	} else {
		error = sample_stat(sample, path, &status);
	}
	if (error == 0 && !S_ISREG(status.st_mode))
		error = ESTALE;
	if (error == 0)
		error = sample_temporary(sample, truncate != 0 ? (off_t)0 : status.st_size, held);

	/* A truncating OPEN is also the MODIFY, so it is recorded before it is answered. */
	if (error == 0 && truncate != 0) {
		(void)pthread_mutex_lock(&sample->names);
		if (fsync(held->local) != 0)
			error = errno;
		if (error == 0)
			error = sample_record(sample, held, path, 1);
		if (error == 0)
			held->modifying = 1;
		(void)pthread_mutex_unlock(&sample->names);
	}
	if (error != 0) {
		sample_content_put(sample, held);
		return error;
	}

	sample_attributes(&status, node, &attr);
	sample_overlay(sample, node, &attr);
	if (truncate != 0) {
		if (fstat(held->local, &status) == 0) {
			attr.mtime = (int64_t)status.st_mtim.tv_sec;
			attr.mtime_nsec = (uint32_t)status.st_mtim.tv_nsec;
			attr.ctime = (int64_t)status.st_ctim.tv_sec;
			attr.ctime_nsec = (uint32_t)status.st_ctim.tv_nsec;
		}
		attr.size = 0U;
		attr.blocks = 0U;
	}

	/* The content is known before the answer, after which its requests come. */
	(void)pthread_mutex_lock(&sample->lock);
	held->next = sample->contents;
	sample->contents = held;
	(void)pthread_mutex_unlock(&sample->lock);

	error = userfs_answer_open(call, held->local, 0U, &attr);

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
	sample_received(sample);
	held = sample_content_find(sample, content);
	if (held == NULL || held->source < 0) {
		if (held != NULL)
			sample_content_put(sample, held);
		return EIO;
	}

	error = sample_fetch_units(sample, held, offset, length);
	sample_content_put(sample, held);
	if (error != 0)
		return error;

	(void)userfs_answer_done(call);

	/* Succeeded: the call is answered. */
	return 0;
}

/*
 * Ends a content: a modified one is copied back over its source, and its
 * local file is removed.  An OPEN of the same node waits until this is over.
 */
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

	sample = context;

	/* The mark is set before the next request is taken. */
	(void)pthread_mutex_lock(&sample->lock);
	for (held = sample->contents; held != NULL; held = held->next) {
		if (held->content == content)
			break;
	}
	if (held != NULL) {
		held->releasing = 1;
		held->late[0].tv_sec = 0;
		held->late[0].tv_nsec = UTIME_OMIT;
		held->late[1] = held->late[0];
	}
	if (held != NULL && sample_node(sample, node) != NULL)
		sample_node(sample, node)->releasing++;
	(void)pthread_mutex_unlock(&sample->lock);
	sample_received(sample);
	if (held == NULL)
		return;

	if (held->modifying != 0 && (flags & USERFS_RELEASE_MODIFIED) != 0U && (flags & USERFS_RELEASE_UNUSED) == 0U) {
		sample_copy_back(sample, held, attr);
	} else {
		/* A truncating OPEN nobody used leaves the source as it was. */
		if (held->modifying != 0) {
			(void)pthread_mutex_lock(&sample->names);
			(void)sample_record(sample, held, ".", 0);
			(void)pthread_mutex_unlock(&sample->names);
		}
		if (held->cache[0] != '\0') {
			char path[PATH_MAX];

			(void)snprintf(path, sizeof(path), "%s/%s", sample->cache, held->cache);
			(void)unlink(path);
		}
	}

	(void)pthread_mutex_lock(&sample->lock);
	for (link = &sample->contents; *link != NULL; link = &(*link)->next) {
		if (*link == held) {
			*link = held->next;
			break;
		}
	}
	if (sample_node(sample, node) != NULL)
		sample_node(sample, node)->releasing--;
	(void)pthread_cond_broadcast(&sample->released);
	(void)pthread_mutex_unlock(&sample->lock);

	sample_content_put(sample, held);
}

/*
 * Copies a modified local file over its source and records the change over.
 * On a failure the local file and the record stay, and the next start of a
 * daemon puts them back.
 *
 * Requests after the RELEASE are served while the copy is made.  A name, a
 * mode or a time they gave the file is newer than the RELEASE's and stays.
 */
static void
sample_copy_back(
	struct sample *sample,
	struct sample_content *content,
	const struct userfs_attr *attr)
{
	struct sample_node *known;
	struct timespec mtime;
	struct stat status;
	char path[PATH_MAX];
	char cache[PATH_MAX];
	char temporary[64];
	uint32_t type;
	int dead;
	int error;

	(void)snprintf(cache, sizeof(cache), "%s/%s", sample->cache, content->cache);
	mtime.tv_sec = (time_t)attr->mtime;
	mtime.tv_nsec = (long)attr->mtime_nsec;

	/* The copy is made outside names, so that other changes do not wait for it. */
	error = 0;
	if (fsync(content->local) != 0)
		error = errno;
	if (error == 0)
		error = sample_path(sample, content->node, path, sizeof(path), &type, &dead);
	if (error == 0 && dead == 0)
		error = journal_copy(sample->source, cache, path, &mtime, temporary, sizeof(temporary));

	(void)pthread_mutex_lock(&sample->names);
	if (error == 0 && dead == 0) {
		/* The name may have moved or gone while the copy was made. */
		error = sample_path(sample, content->node, path, sizeof(path), &type, &dead);

		/* The copy has the mode from its beginning, and the times of the RELEASE. */
		if (error == 0 && dead == 0 && sample_stat(sample, path, &status) == 0 &&
		    fchmodat(sample->source, temporary, status.st_mode & 0777, 0) != 0)
			error = errno;
		if (error == 0 && dead == 0 && utimensat(sample->source, temporary, content->late, AT_SYMLINK_NOFOLLOW) != 0)
			error = errno;
		if (error == 0 && dead == 0)
			error = journal_replace(sample->source, temporary, path);

		/* The copy is not a change: programs go on seeing the change time of their last write. */
		if (error == 0 && dead == 0 && sample_stat(sample, path, &status) == 0) {
			(void)pthread_mutex_lock(&sample->lock);
			known = sample_node(sample, content->node);
			known->copied = status.st_ctim;
			known->shown.tv_sec = (time_t)attr->ctime;
			known->shown.tv_nsec = (long)attr->ctime_nsec;

			/* A time given since then went into the local file too, whose change time was answered. */
			if (content->late[1].tv_nsec != UTIME_OMIT && fstat(content->local, &status) == 0)
				known->shown = status.st_ctim;
			(void)pthread_mutex_unlock(&sample->lock);
		}
		if (error != 0 || dead != 0)
			(void)unlinkat(sample->source, temporary, 0);
	}
	if (error == 0) {
		error = sample_record(sample, content, ".", 0);
		if (error == 0)
			(void)unlink(cache);
	}
	(void)pthread_mutex_unlock(&sample->names);

	if (error != 0)
		fprintf(stderr, "userfs-sample: a change is kept in %s: %s\n", cache, strerror(error));
}

/* Lets the next request be taken once this one's place in the order is held. */
static void
sample_received(
	struct sample *sample)
{
	if (pthread_getspecific(sample->receiving) == NULL)
		return;

	(void)pthread_setspecific(sample->receiving, NULL);
	(void)pthread_mutex_unlock(&sample->receive);
}

/* Tells whether a name is one of the daemon's own files in the source. */
static int
sample_hidden(
	const char *name)
{
	return strncmp(name, JOURNAL_UPLOAD_PREFIX, sizeof(JOURNAL_UPLOAD_PREFIX) - 1U) == 0;
}

/* Finds a content and takes a reference of it; NULL when there is none. */
static struct sample_content *
sample_content_find(
	struct sample *sample,
	uint64_t content)
{
	struct sample_content *held;

	(void)pthread_mutex_lock(&sample->lock);
	for (held = sample->contents; held != NULL; held = held->next) {
		if (held->content == content)
			break;
	}
	if (held != NULL)
		held->references++;
	(void)pthread_mutex_unlock(&sample->lock);

	/* Reports the content, which sample_content_put gives back. */
	return held;
}

/*
 * Puts into the attributes of a source file what only the daemon knows: the
 * change time from before a copy back while the source is still that copy,
 * and the size and times of the local file while that is being changed.
 */
static void
sample_overlay(
	struct sample *sample,
	uint64_t node,
	struct userfs_attr *attr)
{
	const struct sample_node *known;
	struct sample_content *held;
	struct stat status;

	(void)pthread_mutex_lock(&sample->lock);
	known = sample_node(sample, node);
	if (known != NULL && known->copied.tv_sec == attr->ctime && known->copied.tv_nsec == (long)attr->ctime_nsec) {
		attr->ctime = (int64_t)known->shown.tv_sec;
		attr->ctime_nsec = (uint32_t)known->shown.tv_nsec;
	}
	for (held = sample->contents; held != NULL; held = held->next) {
		if (held->node != node || held->modifying == 0 || fstat(held->local, &status) != 0)
			continue;
		attr->size = (uint64_t)status.st_size;
		attr->blocks = (uint64_t)status.st_blocks;
		attr->mtime = (int64_t)status.st_mtim.tv_sec;
		attr->mtime_nsec = (uint32_t)status.st_mtim.tv_nsec;
		attr->ctime = (int64_t)status.st_ctim.tv_sec;
		attr->ctime_nsec = (uint32_t)status.st_ctim.tv_nsec;
	}
	(void)pthread_mutex_unlock(&sample->lock);
}

/* Appends a line of a content to the record; the caller holds names. */
static int
sample_record(
	struct sample *sample,
	const struct sample_content *content,
	const char *path,
	int modifying)
{
	struct journal_record record;
	struct stat status;
	int error;

	if (sample->journal == NULL)
		return 0;
	if (fstat(content->local, &status) != 0)
		return errno;

	memset(&record, 0, sizeof(record));
	record.node = content->node;
	record.path = (char *)path;
	record.cache = (char *)content->cache;
	record.size = (uint64_t)status.st_size;
	record.mtime = (int64_t)status.st_mtim.tv_sec;
	record.mtime_nsec = (uint32_t)status.st_mtim.tv_nsec;
	record.modifying = modifying;
	memcpy(record.boot, sample->boot, sizeof(record.boot));
	error = journal_append(sample->journal, &record);

	/* Reports 0 once the line is durable. */
	return error;
}

/*
 * Makes the node of a path that is gone dead: it keeps what it had, and a
 * change of its file is not copied back.  Gives its number, or 0.  The caller
 * holds names.
 */
static uint64_t
sample_forget(
	struct sample *sample,
	const char *path,
	const struct stat *status,
	struct userfs_attr *attr)
{
	struct sample_content *held;
	uint64_t node;

	node = sample_number(sample, path, (uint32_t)(status->st_mode & S_IFMT));
	if (node == 0U)
		return 0U;

	sample_attributes(status, node, attr);
	sample_overlay(sample, node, attr);
	attr->nlink = 0U;

	(void)pthread_mutex_lock(&sample->lock);
	sample_node(sample, node)->dead = 1;
	sample_node(sample, node)->last = *attr;
	sample_note(sample, (size_t)(sample_node(sample, node) - sample->nodes));
	for (held = sample->contents; held != NULL; held = held->next) {
		if (held->node == node && held->modifying != 0)
			(void)sample_record(sample, held, ".", 0);
	}
	(void)pthread_mutex_unlock(&sample->lock);

	/* Reports the number, which is not given to another path again. */
	return node;
}

/* Renames the paths of a moved node and of what is below it; the caller holds names. */
static void
sample_move(
	struct sample *sample,
	const char *from,
	const char *to)
{
	struct sample_content *held;
	char *path;
	size_t length;
	size_t size;
	size_t i;

	length = strlen(from);
	(void)pthread_mutex_lock(&sample->lock);
	for (i = 0U; i < sample->node_count; i++) {
		if (sample->nodes[i].dead != 0 || strncmp(sample->nodes[i].path, from, length) != 0 ||
		    (sample->nodes[i].path[length] != '\0' && sample->nodes[i].path[length] != '/'))
			continue;
		size = strlen(to) + strlen(sample->nodes[i].path + length) + 1U;
		path = malloc(size);
		if (path == NULL) {
			/* Without memory the node is given up, and its path is looked up anew. */
			sample->nodes[i].dead = 1;
			sample_note(sample, i);
			continue;
		}
		(void)snprintf(path, size, "%s%s", to, sample->nodes[i].path + length);
		free(sample->nodes[i].path);
		sample->nodes[i].path = path;
		sample_note(sample, i);

		/* A file being changed is recorded under its new path. */
		for (held = sample->contents; held != NULL; held = held->next) {
			if (sample_node(sample, held->node) == &sample->nodes[i] && held->modifying != 0)
				(void)sample_record(sample, held, path, 1);
		}
	}
	(void)pthread_mutex_unlock(&sample->lock);
}

/* Gives the node number of a path, a new one the first time; 0 when there is no memory. */
static uint64_t
sample_number(
	struct sample *sample,
	const char *path,
	uint32_t type)
{
	char *copy;
	size_t i;
	uint64_t number;

	number = 0U;
	(void)pthread_mutex_lock(&sample->lock);

	for (i = 0U; i < sample->node_count; i++) {
		if (sample->nodes[i].dead == 0 && sample->nodes[i].type == type && strcmp(sample->nodes[i].path, path) == 0) {
			number = i == 0U ? USERFS_ROOT_NODE : sample->first + i;
			break;
		}
	}

	if (number == 0U && sample_reserve(sample) == 0) {
		copy = strdup(path);
		if (copy != NULL) {
			memset(&sample->nodes[sample->node_count], 0, sizeof(sample->nodes[0]));
			sample->nodes[sample->node_count].path = copy;
			sample->nodes[sample->node_count].type = type;
			number = i == 0U ? USERFS_ROOT_NODE : sample->first + i;
			sample->node_count++;
			sample_note(sample, i);
		}
	}

	(void)pthread_mutex_unlock(&sample->lock);

	/* Reports the number, which is never given to another path. */
	return number;
}

/* Makes room for one more node; 0 or ENOMEM.  The caller holds lock. */
static int
sample_reserve(
	struct sample *sample)
{
	struct sample_node *nodes;
	size_t room;

	if (sample->node_count < sample->node_room)
		return 0;

	room = sample->node_room == 0U ? 64U : sample->node_room * 2U;
	nodes = realloc(sample->nodes, room * sizeof(*nodes));
	if (nodes == NULL)
		return ENOMEM;
	sample->nodes = nodes;
	sample->node_room = room;

	/* Succeeded: one more node has room. */
	return 0;
}

/*
 * Writes what a node is now into the table of node numbers, before its number
 * is answered; the root's is the same in every daemon.  The caller holds lock.
 */
static void
sample_note(
	struct sample *sample,
	size_t index)
{
	struct journal_number line;
	const struct sample_node *known;
	int error;

	if (sample->numbers < 0 || index == 0U)
		return;

	known = &sample->nodes[index];
	line.index = (uint64_t)index;
	line.type = known->dead != 0 ? 0U : known->type;
	line.path = known->dead != 0 ? (char *)"" : known->path;
	error = journal_number_append(sample->numbers, &line);
	if (error != 0)
		sample_numbers_drop(sample, error);
}

/*
 * Takes over the node numbers an earlier daemon of this boot gave, so that what
 * the kernel knows by number is the same to this one.  Only the root is known
 * and no thread serves yet.
 */
static void
sample_numbers_load(
	struct sample *sample)
{
	struct journal_number *lines;
	struct sample_node *known;
	uint64_t first;
	size_t count;
	size_t i;
	int error;

	first = sample->first;
	error = journal_numbers_open(sample->cache, sample->boot, &sample->first, &lines, &count, &sample->numbers);
	if (error != 0) {
		sample_numbers_drop(sample, error);
		return;
	}

	/* The lines come in their order, so an index is a known one or the next. */
	for (i = 0U; i < count; i++) {
		if (lines[i].index == (uint64_t)sample->node_count) {
			error = sample_reserve(sample);
			if (error != 0)
				break;
			memset(&sample->nodes[sample->node_count], 0, sizeof(sample->nodes[0]));
			sample->node_count++;
		}
		known = &sample->nodes[(size_t)lines[i].index];
		free(known->path);
		known->path = lines[i].path;
		lines[i].path = NULL;
		known->type = lines[i].type;
		known->dead = lines[i].type == 0U;
	}
	journal_numbers_free(lines, count);

	/* Half a table would give numbers again: none of it is used. */
	if (error != 0) {
		while (sample->node_count > 1U)
			free(sample->nodes[--sample->node_count].path);
		sample->first = first;
		sample_numbers_drop(sample, error);
	}
}

/*
 * Empties the table of node numbers and keeps none from now on: an old table
 * would have the next daemon give numbers again, an empty one does not.
 */
static void
sample_numbers_drop(
	struct sample *sample,
	int error)
{
	fprintf(stderr, "userfs-sample: node numbers are not kept: %s\n", strerror(error));
	if (sample->numbers < 0)
		return;

	(void)ftruncate(sample->numbers, 0);
	(void)close(sample->numbers);
	sample->numbers = -1;
}

/* Finds what is known of a node number; NULL for one this daemon never gave.  The caller holds lock. */
static struct sample_node *
sample_node(
	const struct sample *sample,
	uint64_t node)
{
	if (node == USERFS_ROOT_NODE)
		return &sample->nodes[0];
	if (node <= sample->first || node - sample->first >= (uint64_t)sample->node_count)
		return NULL;

	/* Reports the entry, good while lock is held. */
	return &sample->nodes[node - sample->first];
}

/* Copies the path of a node number, and tells its type and whether it is dead. */
static int
sample_path(
	struct sample *sample,
	uint64_t node,
	char *path,
	size_t room,
	uint32_t *type,
	int *dead)
{
	const struct sample_node *known;
	size_t length;
	int error;

	error = ESTALE;
	(void)pthread_mutex_lock(&sample->lock);
	known = sample_node(sample, node);

	/* A node the table only knows as gone has nothing left to answer. */
	if (known != NULL && (known->dead == 0 || known->last.node != 0U)) {
		length = strlen(known->path);
		error = ENAMETOOLONG;
		if (length < room) {
			memcpy(path, known->path, length + 1U);
			*type = known->type;
			*dead = known->dead;
			error = 0;
		}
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

/* Writes the path of a name in a live directory node. */
static int
sample_child_of(
	struct sample *sample,
	uint64_t directory,
	const char *name,
	char *path,
	size_t room)
{
	char parent[PATH_MAX];
	char *child;
	uint32_t type;
	size_t length;
	int dead;
	int error;

	error = sample_path(sample, directory, parent, sizeof(parent), &type, &dead);
	if (error == 0 && dead != 0)
		error = ESTALE;
	if (error != 0)
		return error;

	child = sample_child(parent, name);
	if (child == NULL)
		return EIO;
	length = strlen(child);
	error = ENAMETOOLONG;
	if (length < room) {
		memcpy(path, child, length + 1U);
		error = 0;
	}
	free(child);

	/* Reports 0 with the path written. */
	return error;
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
	int error;

	error = journal_open_parent(sample->source, path, directory, leaf);

	/* Reports 0 with a directory the caller closes. */
	return error;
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
		if (dot != 0 || sample_hidden(entry->d_name) != 0)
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

/*
 * Makes the local file of a content, of the given size.  When nothing is ever
 * copied back it is unlinked at once; else it keeps a name in the cache
 * directory, so that a change left by a daemon that died is found.
 */
static int
sample_temporary(
	const struct sample *sample,
	off_t size,
	struct sample_content *content)
{
	const char *name;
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
	if (local >= 0)
		(void)fcntl(local, F_SETFD, FD_CLOEXEC);
	if (local < 0) {
		error = errno;
		free(path);
		return error;
	}

	error = 0;
	name = strrchr(path, '/') + 1;
	if (sample->readonly != 0) {
		if (unlink(path) != 0)
			error = errno;
	} else {
		(void)snprintf(content->cache, sizeof(content->cache), "%s", name);
	}
	if (error == 0 && ftruncate(local, size) != 0)
		error = errno;
	free(path);
	if (error != 0) {
		(void)close(local);
		return error;
	}

	/* Succeeded: the content closes the file with its last reference. */
	content->local = local;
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

	if (content->source >= 0)
		(void)close(content->source);
	if (content->local >= 0)
		(void)close(content->local);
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

		/*
		 * A request is taken under receive, which its operation gives back once
		 * it holds its place.  Another thread may have taken what woke this one.
		 */
		(void)pthread_mutex_lock(&sample->receive);
		(void)pthread_setspecific(sample->receiving, sample);
		error = userfs_session_serve(sample->session);
		sample_received(sample);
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
	    "usage: userfs-sample -c cache [-b boot-file] [-d microseconds] [-f failures] [-t threads] source directory\n"
	    "       userfs-sample -r [-c cache] [-d microseconds] [-f failures] [-t threads] source directory\n"
	    "The local files are made in cache (with -r, in TMPDIR or /tmp unless -c says).\n"
	    "On live media, where the root is an overlay, keep the cache on tmpfs.\n");
}

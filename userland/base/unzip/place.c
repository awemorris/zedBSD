/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Puts entries into the destination directory without ever writing outside
 * it and without replacing a file unless -o asks for it.
 *
 * Every directory on the way is opened one part at a time with O_NOFOLLOW,
 * so a symbolic link in the destination is never followed.  A file is
 * written under a temporary name in its own directory and given its real
 * name only once all of it was read and checked: with -o by rename, which
 * replaces a symbolic link rather than writing through it, and otherwise by
 * a rename that refuses a name already taken.  Only the temporary file of
 * this run is ever removed, on a failure or a signal.
 *
 * Symbolic links are made after every file, and only when their target stays
 * inside; the mode and time of the directories this run created are set at
 * the very end, the deepest first.
 */

#include "userland/base/unzip/unzip.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The hosts whose archives carry a Unix mode: Unix and macOS. */
#define PLACE_HOST_UNIX		3U
#define PLACE_HOST_MACOS	19U

/* The file types in an archive's Unix mode. */
#define PLACE_TYPE_MASK		0170000U
#define PLACE_TYPE_FILE		0100000U
#define PLACE_TYPE_LINK		0120000U

/* The modes of files and directories whose archive gives none. */
#define PLACE_FILE_MODE		0644
#define PLACE_DIRECTORY_MODE	0755

/* The longest target of a symbolic link. */
#define PLACE_TARGET_MAX	4095

/* How many temporary names are tried before giving up. */
#define PLACE_TEMPORARY_TRIES	1000

/* The attributes a directory is given once everything is in it. */
struct unzip_attributes {
	char *path;
	mode_t mode;
	time_t mtime;
	size_t depth;
};

/* A symbolic link that waits until every file is in place. */
struct unzip_link {
	char *path;
	char *target;
	time_t mtime;
};

/* Where the bytes of one file go. */
struct file_sink {
	int fd;
	int error;
};

/* Where the target of one symbolic link is collected. */
struct text_sink {
	char *text;
	size_t used;
	size_t room;
};

/*
 * The temporary name that would be left behind if the run stopped now: its
 * directory, the name, and whether there is one.  Signals are blocked while
 * they change, and the signal handler removes it.
 */
static int pending_directory;
static char pending_name[32];
static volatile sig_atomic_t pending;

static void catch_signals(void);
static void on_signal(int number);
static void block_signals(sigset_t *previous);
static void restore_signals(const sigset_t *previous);
static unsigned int unix_mode(const struct unzip_entry *entry);
static int place_file(struct unzip_place *place, const struct unzip_archive *archive, const struct unzip_entry *entry, const char *path);
static int fill_file(struct unzip_place *place, const struct unzip_archive *archive, const struct unzip_entry *entry, const char *path, int fd, int parent, const char *leaf);
static int place_directory(struct unzip_place *place, const struct unzip_entry *entry, const char *path);
static int keep_link(struct unzip_place *place, const struct unzip_archive *archive, const struct unzip_entry *entry, const char *path);
static int link_stays_inside(const char *path, const char *target);
static int make_link(struct unzip_place *place, const struct unzip_link *link);
static int finish_directory(struct unzip_place *place, const struct unzip_attributes *record);
static int open_parent(struct unzip_place *place, const char *path, int create, const char **leaf);
static int open_step(struct unzip_place *place, int directory, const char *name, const char *path, size_t length, int create);
static int remember_made(struct unzip_place *place, const char *path, size_t length);
static int create_temporary(struct unzip_place *place, int parent, const char *target);
static void discard_temporary(void);
static int publish(int parent, const char *leaf, int overwrite);
static int write_sink(void *context, const unsigned char *bytes, size_t count);
static int collect_sink(void *context, const unsigned char *bytes, size_t count);
static int failure_status(int error);
static int report_failure(const char *path, int error);
static void print_line(const struct unzip_place *place, const char *what, const char *path, const char *end);
static int compare_paths(const void *left, const void *right);
static int compare_depths(const void *left, const void *right);

/*
 * Opens the destination, creating its last part when it is missing.
 *
 * Returns an exit status; a message has been written when it is not success.
 * A place that opened must be closed with unzip_place_close.
 */
int
unzip_place_open(
	struct unzip_place *place,
	const char *directory,
	const struct unzip_options *options)
{
	int error;
	int status;

	/* Starts with nothing held. */
	memset(place, 0, sizeof(*place));
	place->options = options;

	/* The mask applies to modes the archive does not give. */
	place->mask = umask(0);
	(void)umask(place->mask);

	/* Opens the directory, making it when only it is missing. */
	place->root = open(directory, O_RDONLY | O_DIRECTORY);
	if (place->root < 0 && errno == ENOENT) {
		error = mkdir(directory, 0777);
		if (error != 0 && errno != EEXIST) {
			status = report_failure(directory, errno);
			return status;
		}
		place->root = open(directory, O_RDONLY | O_DIRECTORY);
	}
	if (place->root < 0) {
		status = report_failure(directory, errno);
		return status;
	}

	/* A signal from here on removes the temporary file. */
	catch_signals();

	/* Succeeded: entries can be placed. */
	return UNZIP_SUCCESS;
}

/*
 * Places one entry at path, its cleaned place inside the destination.
 *
 * Returns the exit status of the entry; a message has been written when it
 * is not success.
 */
int
unzip_place_entry(
	struct unzip_place *place,
	const struct unzip_archive *archive,
	const struct unzip_entry *entry,
	const char *path)
{
	unsigned int type;
	int status;

	/* A directory, a symbolic link, or a file; other kinds are not made. */
	type = unix_mode(entry) & PLACE_TYPE_MASK;
	if (entry->directory != 0) {
		status = place_directory(place, entry, path);
	} else if (type == PLACE_TYPE_LINK) {
		status = keep_link(place, archive, entry, path);
	} else if (type != 0 && type != PLACE_TYPE_FILE) {
		unzip_report(path, "special file, not made");
		status = UNZIP_WARNING;
	} else {
		status = place_file(place, archive, entry, path);
	}

	/* Reports how it went. */
	return status;
}

/*
 * Makes the symbolic links and gives the created directories their modes and
 * times.
 *
 * Returns the worst exit status of these steps.
 */
int
unzip_place_finish(
	struct unzip_place *place)
{
	size_t i;
	int status;
	int one;

	/* The links, now that every file is in place. */
	status = UNZIP_SUCCESS;
	for (i = 0; i < place->link_count; i++) {
		one = make_link(place, &place->links[i]);
		status = unzip_worse(status, one);
		if (status == UNZIP_DISK_FULL)
			break;
	}

	/* Looked up by name below, so sorted by name. */
	if (place->made_count != 0)
		qsort(place->made, place->made_count, sizeof(*place->made), compare_paths);

	/* The deepest first, so that a mode never keeps the ones inside out of reach. */
	if (place->directory_count != 0)
		qsort(place->directories, place->directory_count, sizeof(*place->directories), compare_depths);
	for (i = 0; i < place->directory_count; i++) {
		one = finish_directory(place, &place->directories[i]);
		status = unzip_worse(status, one);
	}

	/* Reports the worst. */
	return status;
}

/*
 * Releases everything a place holds.
 */
void
unzip_place_close(
	struct unzip_place *place)
{
	size_t i;

	/* The paths of the created directories. */
	for (i = 0; i < place->made_count; i++)
		free(place->made[i]);
	free(place->made);

	/* The waiting attributes. */
	for (i = 0; i < place->directory_count; i++)
		free(place->directories[i].path);
	free(place->directories);

	/* The waiting links. */
	for (i = 0; i < place->link_count; i++) {
		free(place->links[i].path);
		free(place->links[i].target);
	}
	free(place->links);

	/* The destination. */
	if (place->root >= 0)
		(void)close(place->root);
	place->root = -1;
}

/* Handles the signals that would leave a temporary file, unless they are ignored. */
static void
catch_signals(void)
{
	static const int numbers[] = { SIGINT, SIGTERM, SIGHUP, SIGPIPE };
	struct sigaction action;
	struct sigaction previous;
	size_t i;
	int error;

	memset(&action, 0, sizeof(action));
	action.sa_handler = on_signal;
	(void)sigemptyset(&action.sa_mask);

	/* A signal the caller ignores stays ignored. */
	for (i = 0; i < sizeof(numbers) / sizeof(numbers[0]); i++) {
		error = sigaction(numbers[i], NULL, &previous);
		if (error == 0 && previous.sa_handler != SIG_IGN)
			(void)sigaction(numbers[i], &action, NULL);
	}
}

/* Removes the temporary file and lets the signal end the program. */
static void
on_signal(
	int number)
{
	/* Only calls that are safe in a handler. */
	if (pending != 0)
		(void)unlinkat(pending_directory, pending_name, 0);
	(void)signal(number, SIG_DFL);
	(void)raise(number);
}

/* Holds the signals back while the temporary name changes. */
static void
block_signals(
	sigset_t *previous)
{
	sigset_t set;

	(void)sigemptyset(&set);
	(void)sigaddset(&set, SIGINT);
	(void)sigaddset(&set, SIGTERM);
	(void)sigaddset(&set, SIGHUP);
	(void)sigaddset(&set, SIGPIPE);
	(void)sigprocmask(SIG_BLOCK, &set, previous);
}

/* Lets the signals through again. */
static void
restore_signals(
	const sigset_t *previous)
{
	(void)sigprocmask(SIG_SETMASK, previous, NULL);
}

/* The Unix mode an entry records, 0 when its host records none. */
static unsigned int
unix_mode(
	const struct unzip_entry *entry)
{
	/* Only Unix and macOS put a mode in the high half of the attributes. */
	if (entry->host != PLACE_HOST_UNIX && entry->host != PLACE_HOST_MACOS)
		return 0;

	/* The high half. */
	return entry->external >> 16;
}

/* Writes one file entry; returns its exit status. */
static int
place_file(
	struct unzip_place *place,
	const struct unzip_archive *archive,
	const struct unzip_entry *entry,
	const char *path)
{
	const char *leaf;
	struct stat status;
	int parent;
	int fd;
	int found;
	int result;

	/* Opens the directory the file goes in, making the missing parts. */
	parent = open_parent(place, path, 1, &leaf);
	if (parent < 0) {
		result = report_failure(path, errno);
		return result;
	}

	/* A name already taken is left alone without -o; a directory is never replaced. */
	found = fstatat(parent, leaf, &status, AT_SYMLINK_NOFOLLOW);
	if (found != 0 && errno != ENOENT) {
		result = report_failure(path, errno);
		(void)close(parent);
		return result;
	}
	if (found == 0 && place->options->overwrite == 0) {
		unzip_report(path, "already exists, skipped");
		(void)close(parent);
		return UNZIP_WARNING;
	}
	if (found == 0 && S_ISDIR(status.st_mode)) {
		unzip_report(path, "a directory is in the way");
		(void)close(parent);
		return UNZIP_FAILED;
	}

	/* Writes under a temporary name, then gives it the real one. */
	fd = create_temporary(place, parent, NULL);
	if (fd < 0) {
		result = report_failure(path, errno);
		(void)close(parent);
		return result;
	}
	result = fill_file(place, archive, entry, path, fd, parent, leaf);
	(void)close(parent);

	/* Reports how it went. */
	return result;
}

/* Fills the temporary file and publishes it; closes fd. */
static int
fill_file(
	struct unzip_place *place,
	const struct unzip_archive *archive,
	const struct unzip_entry *entry,
	const char *path,
	int fd,
	int parent,
	const char *leaf)
{
	struct file_sink sink;
	struct timespec times[2];
	const char *what;
	mode_t mode;
	int result;
	int error;
	int status;

	/* The data, checked against the length and CRC. */
	sink.fd = fd;
	sink.error = 0;
	result = unzip_entry_read(archive, entry, write_sink, &sink);
	if (result != UNZIP_READ_OK) {
		(void)close(fd);
		discard_temporary();
		if (result == UNZIP_READ_SINK) {
			status = report_failure(path, sink.error);
			return status;
		}
		unzip_report(path, unzip_read_reason(result));
		if (result == UNZIP_READ_ARCHIVE)
			return UNZIP_BROKEN;
		return UNZIP_FAILED;
	}

	/* The mode without setuid, setgid and sticky, and the archive's time. */
	if (unix_mode(entry) != 0)
		mode = (mode_t)(unix_mode(entry) & 0777U);
	else
		mode = (mode_t)PLACE_FILE_MODE & ~place->mask;
	times[0].tv_sec = 0;
	times[0].tv_nsec = UTIME_NOW;
	times[1].tv_sec = entry->mtime;
	times[1].tv_nsec = 0;

	/* A file system without them (FAT) is a warning, not a failure. */
	status = UNZIP_SUCCESS;
	error = fchmod(fd, mode);
	if (error != 0) {
		unzip_report(path, "cannot set the mode");
		status = UNZIP_WARNING;
	}
	error = futimens(fd, times);
	if (error != 0) {
		unzip_report(path, "cannot set the time");
		status = UNZIP_WARNING;
	}

	/* A write the system held back may fail only now. */
	error = close(fd);
	if (error != 0) {
		error = errno;
		discard_temporary();
		status = report_failure(path, error);
		return status;
	}

	/* Gives the file its name. */
	error = publish(parent, leaf, place->options->overwrite);
	if (error != 0) {
		discard_temporary();
		if (error == EEXIST) {
			unzip_report(path, "already exists, skipped");
			return UNZIP_WARNING;
		}
		status = report_failure(path, error);
		return status;
	}

	/* One line for the file. */
	what = " extracting: ";
	if (entry->method == UNZIP_METHOD_DEFLATED)
		what = "  inflating: ";
	print_line(place, what, path, "");

	/* Succeeded: the file is in place. */
	return status;
}

/* Makes a directory entry and keeps its attributes for the end. */
static int
place_directory(
	struct unzip_place *place,
	const struct unzip_entry *entry,
	const char *path)
{
	struct unzip_attributes *grown;
	struct unzip_attributes *record;
	const char *leaf;
	const char *slash;
	size_t room;
	int parent;
	int fd;
	int status;

	/* The destination itself is there already. */
	if (path[0] == '\0')
		return UNZIP_SUCCESS;

	/* Opens or makes it, part by part. */
	parent = open_parent(place, path, 1, &leaf);
	if (parent < 0) {
		status = report_failure(path, errno);
		return status;
	}
	fd = open_step(place, parent, leaf, path, strlen(path), 1);
	if (fd < 0) {
		status = report_failure(path, errno);
		(void)close(parent);
		return status;
	}
	(void)close(fd);
	(void)close(parent);

	/* Makes room for the attributes. */
	if (place->directory_count == place->directory_room) {
		room = place->directory_room * 2U + 16U;
		grown = realloc(place->directories, room * sizeof(*grown));
		if (grown == NULL) {
			unzip_report(path, "out of memory");
			return UNZIP_FAILED;
		}
		place->directories = grown;
		place->directory_room = room;
	}

	/* The mode and time wait until nothing more is put inside. */
	record = &place->directories[place->directory_count];
	record->path = strdup(path);
	if (record->path == NULL) {
		unzip_report(path, "out of memory");
		return UNZIP_FAILED;
	}
	if (unix_mode(entry) != 0)
		record->mode = (mode_t)(unix_mode(entry) & 0777U);
	else
		record->mode = (mode_t)PLACE_DIRECTORY_MODE & ~place->mask;
	record->mtime = entry->mtime;
	record->depth = 0;
	for (slash = strchr(path, '/'); slash != NULL; slash = strchr(slash + 1, '/'))
		record->depth++;
	place->directory_count++;

	/* One line for the directory. */
	print_line(place, "   creating: ", path, "/");

	/* Succeeded: the directory is there. */
	return UNZIP_SUCCESS;
}

/* Reads a link's target and keeps the link for the end when it stays inside. */
static int
keep_link(
	struct unzip_place *place,
	const struct unzip_archive *archive,
	const struct unzip_entry *entry,
	const char *path)
{
	struct unzip_link *grown;
	struct unzip_link *link;
	struct text_sink sink;
	size_t room;
	size_t length;
	int result;
	int inside;

	/* A target is a path, so a long one is not a link. */
	if (entry->size > PLACE_TARGET_MAX) {
		unzip_report(path, "link target too long");
		return UNZIP_FAILED;
	}

	/* Collects the target. */
	sink.room = (size_t)entry->size + 1U;
	sink.used = 0;
	sink.text = calloc(sink.room, 1);
	if (sink.text == NULL) {
		unzip_report(path, "out of memory");
		return UNZIP_FAILED;
	}
	result = unzip_entry_read(archive, entry, collect_sink, &sink);
	if (result != UNZIP_READ_OK) {
		unzip_report(path, unzip_read_reason(result));
		free(sink.text);
		return UNZIP_FAILED;
	}

	/* A NUL inside would cut it short, and it must not leave the destination. */
	length = strlen(sink.text);
	inside = link_stays_inside(path, sink.text);
	if (length != sink.used || inside == 0) {
		unzip_report(path, "link points outside the destination, not made");
		free(sink.text);
		return UNZIP_FAILED;
	}

	/* Makes room for it. */
	if (place->link_count == place->link_room) {
		room = place->link_room * 2U + 16U;
		grown = realloc(place->links, room * sizeof(*grown));
		if (grown == NULL) {
			unzip_report(path, "out of memory");
			free(sink.text);
			return UNZIP_FAILED;
		}
		place->links = grown;
		place->link_room = room;
	}

	/* Keeps it. */
	link = &place->links[place->link_count];
	link->path = strdup(path);
	if (link->path == NULL) {
		unzip_report(path, "out of memory");
		free(sink.text);
		return UNZIP_FAILED;
	}
	link->target = sink.text;
	link->mtime = entry->mtime;
	place->link_count++;

	/* Succeeded: it is made at the end. */
	return UNZIP_SUCCESS;
}

/*
 * Says whether a link at path with this target stays inside the destination.
 *
 * ".." may only come first, and no more often than the link is deep: after a
 * named part, ".." could climb from wherever a link of that name leads.
 */
static int
link_stays_inside(
	const char *path,
	const char *target)
{
	const char *slash;
	const char *part;
	const char *end;
	size_t depth;
	size_t length;
	int named;

	/* An absolute or empty target leads anywhere or nowhere. */
	if (target[0] == '/' || target[0] == '\0')
		return 0;

	/* How many directories the link lies below the destination. */
	depth = 0;
	for (slash = strchr(path, '/'); slash != NULL; slash = strchr(slash + 1, '/'))
		depth++;

	/* Walks the target's parts. */
	named = 0;
	for (part = target; *part != '\0'; part = end) {
		end = strchr(part, '/');
		if (end == NULL)
			end = part + strlen(part);
		length = (size_t)(end - part);
		if (*end == '/')
			end++;

		if (length == 0 || (length == 1U && part[0] == '.'))
			continue;
		if (length == 2U && part[0] == '.' && part[1] == '.') {
			if (named != 0 || depth == 0)
				return 0;
			depth--;
			continue;
		}
		named = 1;
	}

	/* It never climbed out. */
	return 1;
}

/* Makes one kept link; returns its exit status. */
static int
make_link(
	struct unzip_place *place,
	const struct unzip_link *link)
{
	const char *leaf;
	struct timespec times[2];
	int parent;
	int error;
	int status;

	/* Opens the directory it goes in; a link made before is never followed. */
	parent = open_parent(place, link->path, 1, &leaf);
	if (parent < 0) {
		status = report_failure(link->path, errno);
		return status;
	}

	/* With -o the new link is renamed over the old name, without it the name must be free. */
	if (place->options->overwrite != 0) {
		error = create_temporary(place, parent, link->target);
		if (error == 0) {
			error = publish(parent, leaf, 1);
			if (error != 0)
				discard_temporary();
		} else {
			error = errno;
		}
	} else {
		error = symlinkat(link->target, parent, leaf);
		if (error != 0)
			error = errno;
	}
	if (error == EEXIST) {
		unzip_report(link->path, "already exists, skipped");
		(void)close(parent);
		return UNZIP_WARNING;
	}
	if (error != 0) {
		status = report_failure(link->path, error);
		(void)close(parent);
		return status;
	}

	/* The link's own time, where the file system keeps one. */
	times[0].tv_sec = 0;
	times[0].tv_nsec = UTIME_NOW;
	times[1].tv_sec = link->mtime;
	times[1].tv_nsec = 0;
	(void)utimensat(parent, leaf, times, AT_SYMLINK_NOFOLLOW);
	(void)close(parent);

	/* One line for the link. */
	if (place->options->quiet == 0) {
		fputs("    linking: ", stdout);
		unzip_print_name(stdout, link->path);
		fputs(" -> ", stdout);
		unzip_print_name(stdout, link->target);
		fputc('\n', stdout);
		(void)fflush(stdout);
	}

	/* Succeeded: the link is made. */
	return UNZIP_SUCCESS;
}

/* Gives one created directory its mode and time. */
static int
finish_directory(
	struct unzip_place *place,
	const struct unzip_attributes *record)
{
	const char *leaf;
	struct timespec times[2];
	char **made;
	int parent;
	int fd;
	int failed;
	int status;

	/* A directory that was there before keeps its own mode and time. */
	made = NULL;
	if (place->made_count != 0)
		made = bsearch(&record->path, place->made, place->made_count, sizeof(*place->made), compare_paths);
	if (made == NULL)
		return UNZIP_SUCCESS;

	/* Opens it again, part by part. */
	parent = open_parent(place, record->path, 0, &leaf);
	if (parent < 0) {
		status = report_failure(record->path, errno);
		return status;
	}
	fd = open_step(place, parent, leaf, record->path, strlen(record->path), 0);
	if (fd < 0) {
		status = report_failure(record->path, errno);
		(void)close(parent);
		return status;
	}
	(void)close(parent);

	/* The time first, while the mode still allows it. */
	times[0].tv_sec = 0;
	times[0].tv_nsec = UTIME_NOW;
	times[1].tv_sec = record->mtime;
	times[1].tv_nsec = 0;
	failed = futimens(fd, times);
	failed |= fchmod(fd, record->mode);
	(void)close(fd);
	if (failed != 0) {
		unzip_report(record->path, "cannot set the mode or time");
		return UNZIP_WARNING;
	}

	/* Succeeded: the directory is as the archive says. */
	return UNZIP_SUCCESS;
}

/*
 * Opens the directory that holds the last part of path, one part at a time.
 *
 * Returns a descriptor the caller closes, with *leaf pointing at the last
 * part, or -1 with errno set.
 */
static int
open_parent(
	struct unzip_place *place,
	const char *path,
	int create,
	const char **leaf)
{
	char name[UNZIP_PART_MAX + 1U];
	const char *part;
	const char *slash;
	size_t length;
	int directory;
	int next;
	int error;

	/* Starts at the destination. */
	directory = openat(place->root, ".", O_RDONLY | O_DIRECTORY);
	if (directory < 0)
		return -1;

	/* Goes down through every part but the last. */
	part = path;
	for (slash = strchr(part, '/'); slash != NULL; slash = strchr(part, '/')) {
		length = (size_t)(slash - part);
		if (length > UNZIP_PART_MAX) {
			(void)close(directory);
			errno = ENAMETOOLONG;
			return -1;
		}
		memcpy(name, part, length);
		name[length] = '\0';
		next = open_step(place, directory, name, path, (size_t)(slash - path), create);
		error = errno;
		(void)close(directory);
		if (next < 0) {
			errno = error;
			return -1;
		}
		directory = next;
		part = slash + 1;
	}
	*leaf = part;

	/* Succeeded: the directory of the last part. */
	return directory;
}

/*
 * Opens one directory inside another without following a link, making it
 * first when create asks for it.  The first length bytes of path name it
 * from the destination.
 */
static int
open_step(
	struct unzip_place *place,
	int directory,
	const char *name,
	const char *path,
	size_t length,
	int create)
{
	struct stat status;
	int fd;
	int made;
	int error;

	/* Opens it when it is there. */
	fd = openat(directory, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (fd >= 0)
		return fd;
	if (errno != ENOENT || create == 0)
		return -1;

	/* Makes it; one made meanwhile by another is not ours. */
	made = 1;
	error = mkdirat(directory, name, PLACE_DIRECTORY_MODE);
	if (error != 0) {
		if (errno != EEXIST)
			return -1;
		made = 0;
	}
	fd = openat(directory, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (fd < 0)
		return -1;
	if (made == 0)
		return fd;

	/* The mask must not keep this run from writing into it. */
	error = fstat(fd, &status);
	if (error == 0 && (status.st_mode & 0700) != 0700)
		error = fchmod(fd, (status.st_mode & 0777) | 0700);
	if (error == 0)
		error = remember_made(place, path, length);
	if (error != 0) {
		error = errno;
		(void)close(fd);
		errno = error;
		return -1;
	}

	/* Succeeded: a new directory of this run. */
	return fd;
}

/* Notes a directory this run created; returns 0, or -1 with errno set. */
static int
remember_made(
	struct unzip_place *place,
	const char *path,
	size_t length)
{
	char **grown;
	char *copy;
	size_t room;

	/* Makes room. */
	if (place->made_count == place->made_room) {
		room = place->made_room * 2U + 16U;
		grown = realloc(place->made, room * sizeof(*grown));
		if (grown == NULL)
			return -1;
		place->made = grown;
		place->made_room = room;
	}

	/* Keeps the path. */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return -1;
	memcpy(copy, path, length);
	copy[length] = '\0';
	place->made[place->made_count] = copy;
	place->made_count++;

	/* Succeeded: noted. */
	return 0;
}

/*
 * Creates a temporary file in parent, or a temporary link to target, and
 * remembers it until it is published or discarded.
 *
 * Returns the file's descriptor (0 for a link), or -1 with errno set.
 */
static int
create_temporary(
	struct unzip_place *place,
	int parent,
	const char *target)
{
	sigset_t previous;
	unsigned long number;
	int attempt;
	int result;
	int error;

	/* Names that another process is unlikely to be using. */
	block_signals(&previous);
	result = -1;
	error = EEXIST;
	for (attempt = 0; attempt < PLACE_TEMPORARY_TRIES && error == EEXIST; attempt++) {
		place->sequence++;
		number = ((unsigned long)getpid() * 40503UL + place->sequence) & 0xffffffUL;
		(void)snprintf(pending_name, sizeof(pending_name), ".unzip.%06lx", number);
		if (target == NULL)
			result = openat(parent, pending_name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
		else
			result = symlinkat(target, parent, pending_name);
		error = 0;
		if (result < 0)
			error = errno;
	}
	if (result >= 0) {
		pending_directory = parent;
		pending = 1;
	}
	restore_signals(&previous);

	/* Reports why none could be made. */
	if (result < 0) {
		errno = error;
		return -1;
	}

	/* Succeeded: the temporary exists. */
	return result;
}

/* Removes the temporary file of this run. */
static void
discard_temporary(void)
{
	sigset_t previous;

	block_signals(&previous);
	if (pending != 0)
		(void)unlinkat(pending_directory, pending_name, 0);
	pending = 0;
	restore_signals(&previous);
}

/*
 * Gives the temporary file the name leaf.
 *
 * Without overwrite a name that exists is never replaced.  Returns 0, or the
 * error number.
 */
static int
publish(
	int parent,
	const char *leaf,
	int overwrite)
{
	sigset_t previous;
	int error;
	int result;

	block_signals(&previous);

	/* A rename replaces the old name itself, a symbolic link included. */
	if (overwrite != 0) {
		result = renameat(parent, pending_name, parent, leaf);
	} else {
		result = renameat2(parent, pending_name, parent, leaf, RENAME_NOREPLACE);
		if (result != 0 && (errno == EINVAL || errno == ENOSYS || errno == ENOTSUP)) {
			/* A file system without that refusal: a new hard link refuses too. */
			result = linkat(parent, pending_name, parent, leaf, 0);
			if (result == 0)
				(void)unlinkat(parent, pending_name, 0);
		}
	}
	error = 0;
	if (result != 0)
		error = errno;
	else
		pending = 0;

	restore_signals(&previous);

	/* Reports the error, or 0. */
	return error;
}

/* Writes the data to the file; keeps the error for the message. */
static int
write_sink(
	void *context,
	const unsigned char *bytes,
	size_t count)
{
	struct file_sink *sink;
	size_t done;
	ssize_t wrote;

	sink = context;

	/* Writes until all of it went. */
	done = 0;
	while (done < count) {
		wrote = write(sink->fd, bytes + done, count - done);
		if (wrote < 0 && errno == EINTR)
			continue;
		if (wrote <= 0) {
			sink->error = EIO;
			if (wrote < 0)
				sink->error = errno;
			return -1;
		}
		done += (size_t)wrote;
	}

	/* Succeeded: the bytes are written. */
	return 0;
}

/* Collects a link's target. */
static int
collect_sink(
	void *context,
	const unsigned char *bytes,
	size_t count)
{
	struct text_sink *sink;

	sink = context;

	/* The reading never passes the recorded size, which the room holds. */
	if (count >= sink->room - sink->used)
		return -1;
	memcpy(sink->text + sink->used, bytes, count);
	sink->used += count;

	/* Succeeded: kept. */
	return 0;
}

/* The exit status a failed system call stands for. */
static int
failure_status(
	int error)
{
	/* A full disk or quota stops the whole run. */
	if (error == ENOSPC || error == EDQUOT)
		return UNZIP_DISK_FULL;

	/* Anything else fails this entry. */
	return UNZIP_FAILED;
}

/* Writes why a path failed and returns its exit status. */
static int
report_failure(
	const char *path,
	int error)
{
	const char *reason;
	int status;

	/* A link or a file where a directory should be. */
	reason = strerror(error);
	if (error == ELOOP || error == ENOTDIR)
		reason = "a part of the path is a link or not a directory";
	unzip_report(path, reason);
	status = failure_status(error);

	/* Reports the status. */
	return status;
}

/* Writes one line about an entry, at once, unless -q was given. */
static void
print_line(
	const struct unzip_place *place,
	const char *what,
	const char *path,
	const char *end)
{
	/* -q silences the lines. */
	if (place->options->quiet != 0)
		return;

	fputs(what, stdout);
	unzip_print_name(stdout, path);
	fputs(end, stdout);
	fputc('\n', stdout);
	(void)fflush(stdout);
}

/* Orders two created paths by name. */
static int
compare_paths(
	const void *left,
	const void *right)
{
	const char *const *a;
	const char *const *b;
	int order;

	a = left;
	b = right;

	/* Byte order. */
	order = strcmp(*a, *b);
	return order;
}

/* Orders two waiting directories the deeper first. */
static int
compare_depths(
	const void *left,
	const void *right)
{
	const struct unzip_attributes *a;
	const struct unzip_attributes *b;

	a = left;
	b = right;

	/* The deeper one first. */
	if (a->depth > b->depth)
		return -1;
	if (a->depth < b->depth)
		return 1;

	/* The same depth, in either order. */
	return 0;
}

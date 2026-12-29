/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * SUS file-tree traversal.
 *
 * nftw walks a tree depth first, one directory open at a time per level.
 * With FTW_CHDIR the process also changes its working directory to each
 * directory while it reports the files in it, and returns to the directory it
 * started in when the walk ends.
 *
 * Limits of this implementation:
 * - With FTW_CHDIR one more descriptor is held than the one for each level of
 *   the tree: the descriptor of the starting directory.  The argument that
 *   limits the descriptors is checked but not used.
 * - A symbolic link that makes a directory its own descendant is not
 *   detected; a walk that follows links (without FTW_PHYS) can run until the
 *   path is too long.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>

#if defined(KERN_DYNAMIC_LIBC) || defined(ZEDBSD_STATIC_TLS)
#define FTW_THREAD_LOCAL _Thread_local
#else
#define FTW_THREAD_LOCAL
#endif

/*
 * What one walk shares among its recursive steps.
 *
 * It lives on the stack of nftw for the length of the walk.  saved_directory
 * is the descriptor of the working directory at the start, or -1 without
 * FTW_CHDIR.
 */
struct walk_context {
	int (*callback)(const char *, const struct stat *, int, struct FTW *);
	int flags;
	dev_t root_device;
	int saved_directory;
};

static int base_offset(const char *path);
static int classify_entry(const struct walk_context *context, const char *name, struct stat *status);
static int on_other_device(const struct walk_context *context, const struct stat *status, int level);
static int walk_path(struct walk_context *context, char *path, int level, int parent_directory);
static int walk_directory(struct walk_context *context, char *path, const struct stat *status, struct FTW *info, int parent_directory);

/*
 * Walks a file tree, calling a function for each file.
 *
 * It returns what the function returned when it was not 0, 0 at the end of
 * the walk, or -1 with errno set.
 */
int
nftw(
	const char *path,
	int (*callback)(const char *, const struct stat *, int, struct FTW *),
	int descriptors,
	int flags)
{
	struct walk_context context;
	struct stat status;
	char buffer[PATH_MAX];
	size_t path_length;
	int result;
	int saved_errno;
	int found;

	/* Refuses a missing argument and a flag this function does not know. */
	if (path == NULL || callback == NULL || descriptors < 1 ||
	    (flags & ~(FTW_PHYS | FTW_MOUNT | FTW_DEPTH | FTW_CHDIR | FTW_XDEV))) {
		errno = EINVAL;
		return -1;
	}

	/* Copies the path, which the walk extends in place. */
	path_length = strlen(path);
	if (path_length >= sizeof(buffer)) {
		errno = ENAMETOOLONG;
		return -1;
	}

	/* Copies the path with its terminator. */
	memcpy(buffer, path, path_length + 1);

	/* Learns the device of the root, for FTW_MOUNT and FTW_XDEV. */
	found = stat(path, &status);
	if (found != 0) {
		found = lstat(path, &status);
	}

	/* A root that cannot be examined has no device of its own. */
	if (found != 0) {
		memset(&status, 0, sizeof(status));
	}

	/* Prepares what the walk shares. */
	context.callback = callback;
	context.flags = flags;
	context.root_device = status.st_dev;
	context.saved_directory = -1;

	/* Keeps the starting directory so that the walk can return to it. */
	if ((flags & FTW_CHDIR) != 0) {
		context.saved_directory = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (context.saved_directory < 0)
			return -1;
	}

	/* Walks the tree. */
	result = walk_path(&context, buffer, 0, context.saved_directory);

	/* Returns to the starting directory, whatever way the walk ended. */
	if (context.saved_directory >= 0) {
		saved_errno = errno;
		fchdir(context.saved_directory);
		close(context.saved_directory);
		errno = saved_errno;
	}

	/* What the walk returned. */
	return result;
}

/* Returns the offset of the last component of a path. */
static int
base_offset(
	const char *path)
{
	const char *slash;

	/* The last component starts after the last slash. */
	slash = strrchr(path, '/');
	if (slash == NULL)
		return 0;

	/* The offset just after the slash. */
	return (int)(slash + 1 - path);
}

/*
 * Examines a file and says what kind of file it is for the callback.
 *
 * It returns FTW_F, FTW_D, FTW_SL, FTW_SLN or FTW_NS; status is valid for
 * all but FTW_NS.
 */
static int
classify_entry(
	const struct walk_context *context,
	const char *name,
	struct stat *status)
{
	int failed;
	int link_found;
	int is_link;
	int is_dir;

	/* Follows symbolic links unless the walk is physical. */
	if ((context->flags & FTW_PHYS) != 0) {
		failed = lstat(name, status);
	} else {
		failed = stat(name, status);
	}

	/* A file that cannot be examined may be a link to nothing. */
	if (failed != 0) {
		link_found = lstat(name, status);
		is_link = 0;
		if (link_found == 0) {
			is_link = S_ISLNK(status->st_mode);
		}

		/* A link whose target is missing. */
		if (is_link != 0)
			return FTW_SLN;

		/* Nothing is known about the file. */
		memset(status, 0, sizeof(*status));
		return FTW_NS;
	}

	/* A link that was not followed. */
	is_link = S_ISLNK(status->st_mode);
	if (is_link != 0)
		return FTW_SL;

	/* A directory. */
	is_dir = S_ISDIR(status->st_mode);
	if (is_dir != 0)
		return FTW_D;

	/* Any other file. */
	return FTW_F;
}

/* Tells whether a file below the root is on another device than the root. */
static int
on_other_device(
	const struct walk_context *context,
	const struct stat *status,
	int level)
{
	/* The root itself is on its own device. */
	if (level == 0)
		return 0;

	/* The device differs from the root's. */
	if (status->st_dev != context->root_device)
		return 1;

	/* The same device. */
	return 0;
}

/*
 * Reports one file and, for a directory, walks into it.
 *
 * path holds the path of the file and has room to be extended; it is left as
 * it was found.  parent_directory is the descriptor to return to after the
 * files of a directory have been reported, with FTW_CHDIR.
 */
static int
walk_path(
	struct walk_context *context,
	char *path,
	int level,
	int parent_directory)
{
	struct stat status;
	struct FTW info;
	const char *name;
	int kind;
	int other_device;
	int result;

	/* Where the last component starts, and what to examine. */
	info.base = base_offset(path);
	info.level = level;
	name = path;
	if ((context->flags & FTW_CHDIR) != 0 && level > 0) {
		name = path + info.base;
	}

	/* Examines the file. */
	kind = classify_entry(context, name, &status);

	/* With FTW_MOUNT, a file on another device is not reported at all. */
	other_device = 0;
	if (kind != FTW_NS && kind != FTW_SLN) {
		other_device = on_other_device(context, &status, level);
	}

	/* FTW_MOUNT leaves a file on another device out of the report. */
	if (other_device != 0 && (context->flags & FTW_MOUNT) != 0)
		return 0;

	/* A file that is not a directory is reported as it is. */
	if (kind != FTW_D) {
		result = context->callback(path, &status, kind, &info);
		return result;
	}

	/* With FTW_XDEV, a directory on another device is reported but not entered. */
	if (other_device != 0 && (context->flags & FTW_XDEV) != 0) {
		kind = FTW_D;
		if ((context->flags & FTW_DEPTH) != 0) {
			kind = FTW_DP;
		}

		/* Reports the directory once. */
		result = context->callback(path, &status, kind, &info);
		return result;
	}

	/* Walks the directory. */
	result = walk_directory(context, path, &status, &info, parent_directory);

	/* What the walk of the directory returned. */
	return result;
}

/*
 * Walks one directory: reports it, then each of its entries.
 *
 * With FTW_CHDIR the process is in the directory while its entries are
 * reported and is back in the parent when the directory itself is reported.
 */
static int
walk_directory(
	struct walk_context *context,
	char *path,
	const struct stat *status,
	struct FTW *info,
	int parent_directory)
{
	DIR *directory;
	struct dirent *entry;
	const char *name;
	size_t length;
	size_t name_length;
	int result;
	int moved;
	int saved_errno;
	int closed;
	int dot;
	int dot_dot;

	/* Opens the directory, by its short name when the process is in its parent. */
	name = path;
	if ((context->flags & FTW_CHDIR) != 0 && info->level > 0) {
		name = path + info->base;
	}

	/* Opens the directory for reading its entries. */
	directory = opendir(name);

	/* A directory that cannot be read is reported as such. */
	if (directory == NULL) {
		result = context->callback(path, status, FTW_DNR, info);
		return result;
	}

	/* Reports the directory before its entries, unless the walk is depth first. */
	if ((context->flags & FTW_DEPTH) == 0) {
		result = context->callback(path, status, FTW_D, info);
		if (result != 0) {
			closedir(directory);
			return result;
		}
	}

	/* Enters the directory, so that its entries can be examined by name. */
	if ((context->flags & FTW_CHDIR) != 0) {
		moved = fchdir(dirfd(directory));
		if (moved != 0) {
			saved_errno = errno;
			closedir(directory);
			errno = saved_errno;
			return -1;
		}
	}

	/* Reports each entry of the directory. */
	length = strlen(path);
	entry = readdir(directory);
	while (entry != NULL) {
		dot = strcmp(entry->d_name, ".");
		dot_dot = strcmp(entry->d_name, "..");
		if (dot != 0 && dot_dot != 0) {
			name_length = strlen(entry->d_name);
			if (length + 1 + name_length >= PATH_MAX) {
				closedir(directory);
				errno = ENAMETOOLONG;
				return -1;
			}

			/* Extends the path by the name of the entry and walks it. */
			path[length] = '/';
			memcpy(path + length + 1, entry->d_name, name_length + 1);
			result = walk_path(context, path, info->level + 1, dirfd(directory));
			path[length] = '\0';
			if (result != 0) {
				closedir(directory);
				return result;
			}
		}

		/* Reads the next entry. */
		entry = readdir(directory);
	}

	/* Goes back to the parent, where the directory itself is reported. */
	if ((context->flags & FTW_CHDIR) != 0) {
		moved = fchdir(parent_directory);
		if (moved != 0) {
			saved_errno = errno;
			closedir(directory);
			errno = saved_errno;
			return -1;
		}
	}

	/* Closes the directory; a failure to close it ends the walk. */
	saved_errno = errno;
	closed = closedir(directory);
	if (closed != 0)
		return -1;

	/* A successful close keeps the errno the walk had. */
	errno = saved_errno;

	/* A depth first walk reports the directory after its entries. */
	if ((context->flags & FTW_DEPTH) != 0) {
		result = context->callback(path, status, FTW_DP, info);
		return result;
	}

	/* Succeeded: the directory and its entries were reported. */
	return 0;
}

static FTW_THREAD_LOCAL int (*ftw_callback)(const char *, const struct stat *, int);
static int ftw_adapter(const char *p, const struct stat *s, int k, struct FTW *f)
{ (void)f; return ftw_callback(p, s, k); }

int
ftw(const char *path, int (*callback)(const char *, const struct stat *, int),
    int descriptors)
{
	int result;
	if (callback == NULL) { errno = EINVAL; return -1; }
	ftw_callback = callback;
	result = nftw(path, ftw_adapter, descriptors, 0);
	ftw_callback = NULL;
	return result;
}

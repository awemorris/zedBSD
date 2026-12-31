/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mounted file systems as the desktop last told them: the
 * file manager reads no mount table itself, the compositor does (libkeiland's
 * kl_system_machine_mounts, asked by main.c).  main.c puts each answer
 * here (fm_mounts_set); Places and the Trash go through it with the
 * iterator of mounts.h, each over a copy taken when it starts.  Until the
 * first answer the list is empty (as a table that could not be read).
 *
 * The window's thread puts the answers in; the thread of the file operations
 * asks about cloud drives and walks the mounts too.  One lock protects what
 * is known: every function of the interface takes it, and a walk goes over
 * a copy of its own.
 *
 * The daemon of Remote Files tells its mounted servers (servers.c puts them
 * here), which count as served from another machine from that moment, before
 * the desktop's next answer lists them.
 */

#include "mounts.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* How old the mounts known may be before a walk asks for a new reading, in milliseconds. */
#define MOUNTS_FRESH_MS		2000U

/* Maximum number of cloud mount prefixes tracked independently of the FUSE table. */
#define MOUNTS_CLOUD_MAX	16U
#define MOUNTS_CLOUD_PATH_MAX	4096U

/* The file system types that another machine or a program serves, besides the FUSE ones. */
static const char *const mounts_served_types[] = {
	"userfs", "nfs", "nfs4", "cifs", "smb3", "smbfs"
};

/*
 * One walk of the mounts: its own copy of the list, how many, and the
 * next to give.
 */
struct fm_mounts {
	struct kl_machine_mount *list;
	size_t count;
	size_t at;
};

/* Protects the mounts, the cloud drives and the servers known, when the mounts came and whether a new reading is wanted. */
static pthread_mutex_t mounts_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * The mounts of the desktop's last answer and how many; empty (count 0)
 * until the first answer.
 */
static struct kl_machine_mount mounts_known[KL_MACHINE_MOUNTS_MAX];
static size_t mounts_known_count;
static char mounts_cloud[MOUNTS_CLOUD_MAX][MOUNTS_CLOUD_PATH_MAX];
static size_t mounts_cloud_count;

/*
 * The paths of the mounted servers of Remote Files and whether each takes
 * changes, as its daemon last told them, and how many; all are replaced at
 * once by fm_mounts_set_servers and empty (count 0) until the first.
 */
static char mounts_server_paths[FM_MOUNTS_SERVERS][MOUNTS_CLOUD_PATH_MAX];
static int mounts_server_writable[FM_MOUNTS_SERVERS];
static size_t mounts_server_count;

/*
 * When the mounts known came (CLOCK_MONOTONIC, ms; 0: none yet), and
 * whether a walk found them older than MOUNTS_FRESH_MS and wants a new
 * reading (main.c takes it with fm_mounts_wanted).  So a mount made
 * elsewhere (a terminal, the network) shows the next time Places or the
 * Trash is gone through, and the walks the answer itself starts ask for
 * nothing.
 */
static uint64_t mounts_known_ms;
static int mounts_wanted;

static uint64_t mounts_now(void);
static int mounts_is_served(const char *path);
static const char *mounts_holding(const char *path, size_t *length, const char **type);
static size_t mounts_covers(const char *mount, const char *path);
static int mounts_server_side(const char *path);
static int mounts_has_dots(const char *path);

/*
 * Updates known cloud mount prefixes so Trash skips scanning or creating
 * per-volume trash directories inside cloud mounts.
 */
void
fm_mounts_set_cloud(
	const char *const *paths,
	size_t count)
{
	size_t index;
	size_t len;

	pthread_mutex_lock(&mounts_lock);

	/* Clears prior prefixes when none are provided. */
	mounts_cloud_count = 0U;
	if (paths == NULL)
		count = 0U;

	/* Stores up to MOUNTS_CLOUD_MAX non-empty paths that fit. */
	for (index = 0U; index < count && mounts_cloud_count < MOUNTS_CLOUD_MAX; index++) {
		if (paths[index] == NULL || paths[index][0] == '\0')
			continue;
		len = strlen(paths[index]);
		if (len >= MOUNTS_CLOUD_PATH_MAX)
			continue;
		memcpy(mounts_cloud[mounts_cloud_count], paths[index], len + 1U);
		mounts_cloud_count++;
	}

	pthread_mutex_unlock(&mounts_lock);
}

/*
 * Reports whether path equals or lies inside a known cloud mount prefix.
 */
int
fm_mounts_is_cloud(
	const char *path)
{
	size_t index;
	size_t mount_len;
	int match;
	int held;

	/* Ignores empty inputs. */
	if (path == NULL || path[0] == '\0')
		return 0;

	pthread_mutex_lock(&mounts_lock);

	/* Checks each recorded cloud root by path component boundary. */
	held = 0;
	for (index = 0U; index < mounts_cloud_count && held == 0; index++) {
		mount_len = strlen(mounts_cloud[index]);
		if (mount_len == 0U)
			continue;
		if (mount_len == 1U && mounts_cloud[index][0] == '/') {
			if (path[0] == '/')
				held = 1;
			continue;
		}
		match = strncmp(path, mounts_cloud[index], mount_len);
		if (match != 0)
			continue;
		if (path[mount_len] == '\0' || path[mount_len] == '/')
			held = 1;
	}

	pthread_mutex_unlock(&mounts_lock);

	/* Reports whether a recorded cloud mount holds it. */
	return held;
}

/*
 * Puts the mounted servers of Remote Files in place of those known.  Only an
 * absolute path below the root that fits is kept; it takes the writability
 * it is given.
 */
void
fm_mounts_set_servers(
	const struct fm_mounts_server *servers,
	size_t count)
{
	size_t index;
	size_t length;

	pthread_mutex_lock(&mounts_lock);

	/* Forgets the servers known before; no list brings none. */
	mounts_server_count = 0U;
	if (servers == NULL)
		count = 0U;

	/* Keeps each path that can name a mount, up to the most there may be. */
	for (index = 0U; index < count && mounts_server_count < FM_MOUNTS_SERVERS; index++) {
		/* A missing or relative path, or the root itself, is no server's mount. */
		if (servers[index].path == NULL || servers[index].path[0] != '/')
			continue;
		if (servers[index].path[1] == '\0')
			continue;

		/* A path too long to keep whole is not kept cut. */
		length = strlen(servers[index].path);
		if (length >= MOUNTS_CLOUD_PATH_MAX)
			continue;

		/* The mount and whether it takes changes. */
		memcpy(mounts_server_paths[mounts_server_count], servers[index].path, length + 1U);
		mounts_server_writable[mounts_server_count] = servers[index].writable;
		mounts_server_count++;
	}

	pthread_mutex_unlock(&mounts_lock);
}

/*
 * Tells whether a path is a mounted server's, and whether it takes changes
 * (enum fm_mounts_side).
 *
 * Only the text of the path is compared with what was told, so no file system
 * is asked; a path whose text could lead elsewhere is not judged.
 */
int
fm_mounts_server(
	const char *path)
{
	int dots;
	int side;

	/* A missing or relative path names no place to judge. */
	if (path == NULL || path[0] != '/')
		return FM_SIDE_ELSEWHERE;

	/* "." and ".." could leave the mount the letters of the path are in. */
	dots = mounts_has_dots(path);
	if (dots != 0)
		return FM_SIDE_ELSEWHERE;

	pthread_mutex_lock(&mounts_lock);

	side = mounts_server_side(path);

	pthread_mutex_unlock(&mounts_lock);

	/* Succeeded: what the path is to the servers. */
	return side;
}

/*
 * Writes the path of the mount that holds a path: the deepest of the mounts
 * known, of the servers and of the cloud drives, never the root.
 *
 * An empty path is written when no mount holds it, or when the mount does
 * not fit in the room.
 */
void
fm_mounts_of(
	const char *path,
	char *mount,
	size_t size)
{
	const char *held;
	const char *type;
	size_t longest;

	/* No room takes nothing. */
	if (size == 0U)
		return;
	mount[0] = '\0';

	pthread_mutex_lock(&mounts_lock);

	/* Writes the mount that holds it when it fits with its end. */
	held = mounts_holding(path, &longest, &type);
	if (held != NULL && longest < size) {
		memcpy(mount, held, longest);
		mount[longest] = '\0';
	}

	pthread_mutex_unlock(&mounts_lock);
}

/*
 * Tells whether asking about a path may wait for another machine or a
 * program: the mounts are not told yet, or a cloud drive or a mount served
 * from elsewhere holds it.
 */
int
fm_mounts_served(
	const char *path)
{
	int served;

	pthread_mutex_lock(&mounts_lock);

	served = mounts_is_served(path);

	pthread_mutex_unlock(&mounts_lock);

	/* Reports whether it is served from elsewhere. */
	return served;
}

/*
 * Tells whether a move between two paths stays on one file system, as far as
 * the mounts can tell without asking any file system: when another machine or
 * a program serves either path, the two lie on one file system only when one
 * mount holds both.
 *
 * Returns 1 or 0, or -1 when only the file system can tell: both paths are
 * on this computer, or the desktop has not told the mounts yet.
 */
int
fm_mounts_same(
	const char *first,
	const char *second)
{
	const char *first_held;
	const char *second_held;
	const char *type;
	size_t first_length;
	size_t second_length;
	int first_served;
	int second_served;
	int differs;
	int same;

	pthread_mutex_lock(&mounts_lock);

	/*
	 * Before the desktop's first answer the names tell nothing; and both on
	 * this computer, its disks decide, which only the file system knows.
	 */
	first_served = 0;
	second_served = 0;
	if (mounts_known_ms != 0U) {
		first_served = mounts_is_served(first);
		second_served = mounts_is_served(second);
	}
	if (first_served == 0 && second_served == 0) {
		pthread_mutex_unlock(&mounts_lock);
		return -1;
	}

	/* The mounts that hold them; one on the computer's own disk differs from a mount. */
	first_held = mounts_holding(first, &first_length, &type);
	second_held = mounts_holding(second, &second_length, &type);

	/* Two mounts of different names are two file systems. */
	same = 0;
	if (first_held != NULL && second_held != NULL && first_length == second_length) {
		differs = strncmp(first_held, second_held, first_length);
		if (differs == 0)
			same = 1;
	}

	pthread_mutex_unlock(&mounts_lock);

	/* Reports whether one mount holds both. */
	return same;
}

/*
 * Puts the desktop's last answer in place of the mounts known.
 */
void
fm_mounts_set(
	const struct kl_machine_mount *list,
	size_t count)
{
	/* As many as the table holds. */
	if (list == NULL)
		count = 0U;
	if (count > KL_MACHINE_MOUNTS_MAX)
		count = KL_MACHINE_MOUNTS_MAX;

	pthread_mutex_lock(&mounts_lock);

	if (count > 0U)
		memcpy(mounts_known, list, count * sizeof(mounts_known[0]));
	mounts_known_count = count;
	mounts_known_ms = mounts_now();

	pthread_mutex_unlock(&mounts_lock);
}

/*
 * Tells whether a walk wants a new reading of the mounts, once.
 */
int
fm_mounts_wanted(
	void)
{
	int wanted;

	/* Taken: asked once. */
	pthread_mutex_lock(&mounts_lock);

	wanted = mounts_wanted;
	mounts_wanted = 0;

	pthread_mutex_unlock(&mounts_lock);

	/* Succeeded: whether a reading is wanted. */
	return wanted;
}

/*
 * Starts a walk over a copy of the mounts known.
 */
int
fm_mounts_open(
	struct fm_mounts **result)
{
	struct fm_mounts *mounts;
	uint64_t now;

	/* A missing place for the walk. */
	if (result == NULL)
		return EINVAL;

	/* The walk. */
	mounts = calloc(1, sizeof(*mounts));
	if (mounts == NULL)
		return ENOMEM;

	pthread_mutex_lock(&mounts_lock);

	/* Mounts never told, or told a while ago, are asked for again. */
	now = mounts_now();
	if (mounts_known_ms == 0U || now - mounts_known_ms >= MOUNTS_FRESH_MS)
		mounts_wanted = 1;

	/* Its copy of the list (none to copy when none is known). */
	if (mounts_known_count != 0U) {
		mounts->list = calloc(mounts_known_count, sizeof(mounts->list[0]));
		if (mounts->list == NULL) {
			pthread_mutex_unlock(&mounts_lock);
			free(mounts);
			return ENOMEM;
		}
		memcpy(mounts->list, mounts_known, mounts_known_count * sizeof(mounts->list[0]));
		mounts->count = mounts_known_count;
	}

	pthread_mutex_unlock(&mounts_lock);

	/* Succeeded: the caller owns the walk. */
	*result = mounts;
	return 0;
}

/*
 * Gives the next mount of the walk: 1 with it, 0 at the end, -1 (errno
 * EINVAL) for a missing walk or record.
 */
int
fm_mounts_next(
	struct fm_mounts *mounts,
	struct fm_mount *mount)
{
	/* A missing walk or record is a refusal. */
	if (mounts == NULL || mount == NULL) {
		errno = EINVAL;
		return -1;
	}

	/* The end of the walk. */
	if (mounts->at == mounts->count)
		return 0;

	/* The next mount, its strings the walk's until it is closed. */
	mount->path = mounts->list[mounts->at].path;
	mount->type = mounts->list[mounts->at].type;
	mounts->at++;

	/* Succeeded: one mount. */
	return 1;
}

/*
 * Ends a walk.
 */
void
fm_mounts_close(
	struct fm_mounts *mounts)
{
	/* No walk. */
	if (mounts == NULL)
		return;

	/* Its copy and itself. */
	free(mounts->list);
	free(mounts);
}

/* Tells whether asking about a path may wait for another machine or a program; under the lock. */
static int
mounts_is_served(
	const char *path)
{
	const char *held;
	const char *type;
	size_t longest;
	size_t index;
	int match;

	/* Nothing is known before the desktop's first answer. */
	if (mounts_known_ms == 0U)
		return 1;

	/* The computer's own disk holds what no mount does. */
	held = mounts_holding(path, &longest, &type);
	if (held == NULL)
		return 0;

	/* A cloud drive is served by its daemon. */
	if (type == NULL)
		return 1;

	/* The file systems of another machine. */
	for (index = 0U; index < sizeof(mounts_served_types) / sizeof(mounts_served_types[0]); index++) {
		match = strcmp(type, mounts_served_types[index]);
		if (match == 0)
			return 1;
	}

	/* A file system served by a program (FUSE and its variants, but not the control file system). */
	match = strncmp(type, "fuse", strlen("fuse"));
	if (match != 0)
		return 0;
	match = strcmp(type, "fusectl");
	if (match == 0)
		return 0;

	/* Succeeded: a program serves it. */
	return 1;
}

/*
 * The deepest of the mounts known, of the servers and of the cloud drives
 * that holds a path (NULL when the computer's own disk does), with the length
 * of its path and its type: a server's is "userfs" and a cloud drive's NULL,
 * each winning over a mount at the same depth.  Under the lock: what it gives
 * points into the tables.
 */
static const char *
mounts_holding(
	const char *path,
	size_t *length,
	const char **type)
{
	const char *held;
	size_t longest;
	size_t covered;
	size_t index;

	/* The deepest of the mounts told by the desktop. */
	held = NULL;
	longest = 0U;
	*type = NULL;
	for (index = 0U; index < mounts_known_count; index++) {
		covered = mounts_covers(mounts_known[index].path, path);
		if (covered > longest) {
			longest = covered;
			held = mounts_known[index].path;
			*type = mounts_known[index].type;
		}
	}

	/* A server as deep or deeper wins, also before the desktop lists it. */
	for (index = 0U; index < mounts_server_count; index++) {
		covered = mounts_covers(mounts_server_paths[index], path);
		if (covered != 0U && covered >= longest) {
			longest = covered;
			held = mounts_server_paths[index];
			*type = "userfs";
		}
	}

	/* A cloud drive as deep or deeper wins. */
	for (index = 0U; index < mounts_cloud_count; index++) {
		covered = mounts_covers(mounts_cloud[index], path);
		if (covered != 0U && covered >= longest) {
			longest = covered;
			held = mounts_cloud[index];
			*type = NULL;
		}
	}

	/* Succeeded: what holds the path, and how long its path is. */
	*length = longest;
	return held;
}

/*
 * The length of a mount's path when the path is the mount or lies below it,
 * else 0; the root (a path of one character) covers nothing here.
 */
static size_t
mounts_covers(
	const char *mount,
	const char *path)
{
	size_t length;
	int match;

	/* The root and an empty entry hold nothing. */
	length = strlen(mount);
	if (length <= 1U)
		return 0U;

	/* The path starts with the mount. */
	match = strncmp(path, mount, length);
	if (match != 0)
		return 0U;

	/* It ends there or goes on below it. */
	if (path[length] == '\0' || path[length] == '/')
		return length;

	/* Another name that only starts the same. */
	return 0U;
}

/*
 * What an absolute path without "." and ".." is to the servers (enum
 * fm_mounts_side); under the lock.
 */
static int
mounts_server_side(
	const char *path)
{
	const char *type;
	const char *rest;
	size_t deepest;
	size_t longest;
	size_t covered;
	size_t index;
	size_t holder;

	/* Before the desktop's first answer another mount inside a server's could not be seen. */
	if (mounts_known_ms == 0U)
		return FM_SIDE_ELSEWHERE;

	/* The deepest server's mount that holds the path. */
	deepest = 0U;
	holder = 0U;
	for (index = 0U; index < mounts_server_count; index++) {
		covered = mounts_covers(mounts_server_paths[index], path);
		if (covered > deepest) {
			deepest = covered;
			holder = index;
		}
	}

	/* No server's mount holds it. */
	if (deepest == 0U)
		return FM_SIDE_ELSEWHERE;

	/* Another mount inside the server's holds the path: it is that one's, not the server's. */
	(void)mounts_holding(path, &longest, &type);
	if (longest > deepest)
		return FM_SIDE_ELSEWHERE;

	/* The mount itself, perhaps with slashes after its name. */
	rest = path + deepest;
	while (*rest == '/')
		rest++;
	if (*rest == '\0')
		return FM_SIDE_MOUNT;

	/* Something in it, which takes changes only when the daemon said so. */
	if (mounts_server_writable[holder] != 0)
		return FM_SIDE_WRITABLE;

	/* Succeeded: in a server's mount that takes no change. */
	return FM_SIDE_READ_ONLY;
}

/* Tells whether a path has a "." or ".." part between its slashes. */
static int
mounts_has_dots(
	const char *path)
{
	const char *part;
	size_t length;

	/* Each part of the path, slashes passed over one at a time. */
	for (part = path; *part != '\0'; part += length) {
		/* A slash separates the parts. */
		if (*part == '/') {
			length = 1U;
			continue;
		}

		/* The part's length up to the next slash. */
		length = strcspn(part, "/");

		/* The folder itself, or the one above it. */
		if (length == 1U && part[0] == '.')
			return 1;
		if (length == 2U && part[0] == '.' && part[1] == '.')
			return 1;
	}

	/* No part is either. */
	return 0;
}

/* Reads the monotonic clock in milliseconds (0 when it cannot be read). */
static uint64_t
mounts_now(
	void)
{
	struct timespec now;
	int error;

	/* A clock that fails reads as zero. */
	error = clock_gettime(CLOCK_MONOTONIC, &now);
	if (error != 0)
		return 0;

	/* Succeeded: the time. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

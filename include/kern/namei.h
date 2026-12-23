/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * namei
 */

#ifndef KERN_KERN_NAMEI_H
#define KERN_KERN_NAMEI_H

#include "kern/inode.h"
#include "kern/lock.h"
#include "kern/mount.h"
#include <limits.h>
#include <uapi/limits.h>

#ifndef NAME_MAX
#define NAME_MAX		255U
#endif
#ifndef PATH_MAX
#define PATH_MAX		4096U
#endif
#ifndef KERN_PATH_MAX
# define KERN_PATH_MAX	PATH_MAX
#endif

#define COMPONENT_LAST		0x0001U
#define COMPONENT_DOT		0x0002U
#define COMPONENT_DOTDOT	0x0004U

/* A slash follows the last name, which can then only be a directory. */
#define COMPONENT_DIRECTORY	0x0008U

#define NAMEI_NOFOLLOW_FINAL	0x0001U
#define KERN_SYMLOOP_MAX	40U

#if !KERN_UAPI_HOST_LIBC
_Static_assert(KERN_SYMLOOP_MAX == SYMLOOP_MAX, "SYMLOOP_MAX of <limits.h> is the kernel's");
#endif

struct componentname {
	const char *cn_nameptr;
	size_t cn_namelen;
	unsigned cn_flags;
};

/*
 * A cwdinfo flag: the directory it stands for was opened to search, so a
 * walk of a relative path does not check search permission on that directory
 * itself.  The walk checks every directory it enters.  The value 0x1 belongs
 * to the cwdinfo allocator.
 */
#define CWDINFO_SEARCH_GRANTED 0x00000002U

struct cwdinfo {
	refcount_t refs;
	struct spinlock lock;
	unsigned flags;
	struct path root;
	struct path cwd;
};

int
namei_at(
	struct cwdinfo *context,
	const char *path,
	struct inode **result);

int
namei_path_at(
	struct cwdinfo *context,
	const char *path,
	struct path *result);

int
namei_path_flags_at(
	struct cwdinfo *context,
	const char *path,
	unsigned flags,
	struct path *result);

int
namei_path_create_at(
	struct cwdinfo *context,
	const char *path,
	unsigned flags,
	struct path *result,
	struct path *parent,
	struct componentname *last,
	char storage[NAME_MAX + 1U]);

int
namei_parent_at(
	struct cwdinfo *context,
	const char *path,
	struct inode **parent,
	struct componentname *last,
	char storage[NAME_MAX + 1U]);

int
namei_parent_path_at(
	struct cwdinfo *context,
	const char *path,
	struct path *parent,
	struct componentname *last,
	char storage[NAME_MAX + 1U]);

int
cwdinfo_init(
	struct cwdinfo *context,
	const struct path *root);

int
cwdinfo_clone(
	const struct cwdinfo *source,
	struct cwdinfo **result);

void
cwdinfo_retain(
	struct cwdinfo *context);

void
cwdinfo_release(
	struct cwdinfo *context);

void
cwdinfo_destroy(
	struct cwdinfo *context);

int
fs_chdir(
	struct cwdinfo *context,
	const char *path);

int
fs_chdir_path(
	struct cwdinfo *context,
	const struct path *directory);

int
fs_chroot(
	struct cwdinfo *context,
	const char *path);

int
fs_getcwd(
	const struct cwdinfo *context,
	char *buffer,
	size_t capacity);

int
fs_path_of(
	const struct cwdinfo *context,
	const struct path *target,
	char *buffer,
	size_t capacity);

#endif

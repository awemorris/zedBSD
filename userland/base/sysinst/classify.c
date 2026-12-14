/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Path classification for atomic system upgrades.
 */

#include "sysinst.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static int
su_prefix_match(const char *path, const char *prefix)
{
	size_t len = strlen(prefix);

	if (strncmp(path, prefix, len) != 0)
		return 0;
	return path[len] == '\0' || path[len] == '/';
}

/* The directories the system must have whatever their class, and their modes. */
static const struct {
	const char *path;
	uint32_t mode;
} su_required_directories[] = {
	{ "var/tmp", 01777U },
	{ "var/mail", 01777U },
	{ "shm", 01777U }
};

#define SU_REQUIRED_DIRECTORY_COUNT (sizeof(su_required_directories) / sizeof(su_required_directories[0]))

/*
 * The mode of a directory the system must have whatever its class.  Returns 0
 * for a path that is not one.  (A path under var is the system's own to keep,
 * so the class's rule does not make it; su_required_dirs_make() does.)
 */
uint32_t
su_required_directory_mode(const char *rel_path)
{
	size_t i;

	if (rel_path == NULL)
		return 0U;
	while (*rel_path == '/')
		rel_path++;
	for (i = 0; i < SU_REQUIRED_DIRECTORY_COUNT; i++) {
		if (strcmp(rel_path, su_required_directories[i].path) == 0)
			return su_required_directories[i].mode;
	}
	return 0U;
}

/*
 * Makes the directories the system must have when they are missing, and gives
 * them their mode (also when the umask or an older upgrade left another).  The
 * upgrade's last step (su_base_after) calls it, so the new sysinst does it
 * whichever sysinst put the root file system in place.  Something that is not
 * a directory is left as it is.  Returns 0, or the errno of the first failure
 * (the others are still tried).
 */
int
su_required_dirs_make(int root_fd)
{
	struct stat status;
	const char *path;
	uint32_t mode;
	size_t i;
	int result;
	int error;

	result = 0;
	for (i = 0; i < SU_REQUIRED_DIRECTORY_COUNT; i++) {
		path = su_required_directories[i].path;
		mode = su_required_directories[i].mode;
		error = 0;
		if (fstatat(root_fd, path, &status, AT_SYMLINK_NOFOLLOW) != 0) {
			if (errno != ENOENT) {
				error = errno;
			} else if (mkdirat(root_fd, path, 0755) != 0 && errno != EEXIST) {
				error = errno;
			} else if (fchmodat(root_fd, path, (mode_t)mode, AT_SYMLINK_NOFOLLOW) != 0) {
				error = errno;
			}
		} else if (!S_ISDIR(status.st_mode)) {
			fprintf(stderr, "sysinst: /%s is not a directory; left as it is\n", path);
		} else if ((status.st_mode & 07777U) != mode) {
			if (fchmodat(root_fd, path, (mode_t)mode, AT_SYMLINK_NOFOLLOW) != 0)
				error = errno;
		}
		if (error != 0) {
			fprintf(stderr, "sysinst: /%s: %s\n", path, strerror(error));
			if (result == 0)
				result = error;
		}
	}
	return result;
}

enum su_path_class
su_classify_path(const char *rel_path)
{
	static const char *const preserve_prefixes[] = {
		"home",
		"tmp",
		"var",
		"dev",
		"proc",
		"run",
		"mnt",
		"boot",
		"usr/local",
		"etc/passwd",
		"etc/group",
		"etc/shadow",
		"etc/fstab",
		"etc/rc.conf",
		"etc/ssh/sshd_config",
		"etc/keiland/autologin",
		"etc/installer-helper.conf"
	};
	static const char *const system_etc_prefixes[] = {
		"etc/ssl/cert.pem",
		"etc/keiland/admin.d",
		"etc/service.d",
		"etc/defaults"
	};
	size_t i;

	if (rel_path == NULL || rel_path[0] == '\0')
		return SU_CLASS_PRESERVE;

	while (*rel_path == '/')
		rel_path++;

	for (i = 0U; i < sizeof(preserve_prefixes) / sizeof(preserve_prefixes[0]); i++) {
		if (su_prefix_match(rel_path, preserve_prefixes[i]))
			return SU_CLASS_PRESERVE;
	}
	for (i = 0U; i < sizeof(system_etc_prefixes) / sizeof(system_etc_prefixes[0]); i++) {
		if (su_prefix_match(rel_path, system_etc_prefixes[i]))
			return SU_CLASS_SYSTEM_ETC;
	}
	if (su_prefix_match(rel_path, "etc"))
		return SU_CLASS_CONFIG_ETC;

	return SU_CLASS_USERLAND;
}

int
su_classify_etc_modified(int root_fd, const char *rel_path, const uint8_t recorded_sha[32])
{
	uint8_t current_sha[32];

	if (su_records_sha256_file(root_fd, rel_path, current_sha) != 0)
		return 0;
	return memcmp(current_sha, recorded_sha, 32U) != 0;
}
